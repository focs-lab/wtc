#include "WTC/Transforms/ProgressPaths.h"
#include "WTC/Transforms/OpReading.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/WTCAttrs.h"
#include "WTC/WTCInterfaces.h"
#include "WTC/WTCOps.h"

#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"


using namespace mlir;
using namespace mlir::wtc;

namespace mlir::wtc {

Level LoopClassifier::levelOf(const LoopClass &c) {
    switch (c.kind) {
    case LoopKind::Counted:
    case LoopKind::SingleWriter:
    case LoopKind::Unknown:
        return Level::wait_free;
    case LoopKind::Retry:
        return Level::lock_free;
    case LoopKind::Wait:
        return Level::blocking_sf;
    case LoopKind::Dual:
        return Level::wait_free;  // the request; its follow-up is the pop's own level
    case LoopKind::Forever:
        return Level::blocking_sf;
    }
    return Level::blocking_sf;
}

void LoopClassifier::note(Evidence &ev, unsigned flag, Operation *op) {
    if (!(ev.flags & flag)) {
        if (flag == evCas || flag == evConstCas || flag == evHelperCas) ev.cas = op;
        if (flag == evRead) ev.read = op;
        if (flag == evPop) ev.pop = op;
        if (flag == evRmw) ev.rmw = op;
        if (flag == evNotRead) ev.notRead = op;
    }
    ev.flags |= flag;
}

// ---- Places.

LoopClassifier::Place LoopClassifier::placeOf(Value address) {
    Place p;
    if (auto t = dyn_cast<cir::PointerType>(address.getType())) p.type = t.getPointee();
    bool haveMember = false;
    llvm::SmallVector<int, 4> back;
    Value v = address;
    for (unsigned guard = 0; guard < 64; ++guard) {
        Operation *d = v.getDefiningOp();
        if (!d) break;
        if (auto m = dyn_cast<cir::GetMemberOp>(d)) {
            if (!haveMember) {
                p.record = cast<cir::PointerType>(m.getAddr().getType()).getPointee();
                p.member = static_cast<int>(m.getIndex());
                haveMember = true;
            }
            back.push_back(static_cast<int>(m.getIndex()));
            v = m.getAddr();
            continue;
        }
        if (isa<cir::GetElementOp, cir::PtrStrideOp>(d)) {
            back.push_back(-1);
            v = d->getOperand(0);
            continue;
        }
        if (isa<cir::BaseClassAddrOp, cir::DerivedClassAddrOp, cir::GetRuntimeMemberOp, cir::ComplexRealPtrOp,
                cir::ComplexImagPtrOp>(d)) {
            back.push_back(-2);
            v = d->getOperand(0);
            continue;
        }
        if (auto c = dyn_cast<cir::CastOp>(d); c && isa<cir::PointerType>(c.getSrc().getType())) {
            // A cast to void or to bytes hides what is there; the type is
            // that of what was cast.
            if (!haveMember && back.empty()) p.type = cast<cir::PointerType>(c.getSrc().getType()).getPointee();
            v = c.getSrc();
            continue;
        }
        if (isa<cir::LaunderOp>(d)) {
            v = d->getOperand(0);
            continue;
        }
        if (Value r = traceToRoot(v); r != v) {
            v = r;
            continue;
        }
        break;
    }
    if (auto slot = v.getDefiningOp<cir::AllocaOp>()) {
        p.object = slot.getOperation();
        p.variable = true;
        if (!paths.escapes(slot)) {
            p.own = slot;
            p.path.assign(back.rbegin(), back.rend());
        }
    } else if (auto gg = v.getDefiningOp<cir::GetGlobalOp>()) {
        p.object = StringAttr::get(gg.getContext(), gg.getName()).getAsOpaquePointer();
    }
    return p;
}

bool LoopClassifier::mayOverlap(const Place &a, const Place &b) {
    if (a.own || b.own) {
        if (a.own != b.own) return false;
        for (auto [x, y] : llvm::zip(a.path, b.path)) {
            if (x == -2 || y == -2) return true;
            if (x >= 0 && y >= 0 && x != y) return false;
        }
        return true;
    }
    if (a.object && b.object && a.object != b.object) return false;
    auto isUnion = [](Type t) {
        auto r = dyn_cast_or_null<cir::RecordType>(t);
        return r && r.isUnion();
    };
    if (isUnion(a.record) || isUnion(b.record)) return true;
    auto whole = [](Type t) { return !t || isa<cir::RecordType, cir::ArrayType, cir::VoidType>(t); };
    auto byte = [](Type t) {
        auto i = dyn_cast<cir::IntType>(t);
        return i && i.getWidth() == 8;
    };
    // Two fields: the same one, or one object inside the other.
    if (a.record && b.record && a.record == b.record && a.member != b.member) return false;
    if (whole(a.type) || whole(b.type)) {
        auto apart = [&](const Place &w, const Place &o) {
            if (!isa_and_nonnull<cir::RecordType>(w.type)) return false;
            const Type in = o.record ? o.record : o.type;
            return in && !isa<cir::VoidType>(in) && !holdsByValue(w.type, in) && !holdsByValue(in, w.type);
        };
        return !apart(a, b) && !apart(b, a);
    }
    if (a.record && b.record && a.record != b.record) return false;
    // By type, as the language's aliasing rules have it; bytes may be
    // anything's.
    return a.type == b.type || byte(a.type) || byte(b.type);
}

// ---- What a function reads and writes.

// Whether an operation keeps the compiler from holding memory in registers
// across it: inline assembly that clobbers memory, or a fence.
static bool isBarrier(Operation *op) {
    if (auto a = dyn_cast<cir::InlineAsmOp>(op)) return a.getConstraints().contains("~{memory}");
    return isa<cir::AtomicFenceOp>(op);
}

// Every atomic and volatile access in a function and in what it calls,
// every compare-and-swap and every pop, and the places of its callers' it
// reads and writes plainly. Coarse on purpose: a call's result, and
// whatever it writes, is taken to depend on all of it.
const LoopClassifier::Reach &LoopClassifier::reachOf(cir::FuncOp f) {
    static const Reach none;
    if (!f || f.getBody().empty()) return none;
    if (auto it = reaches.find(f); it != reaches.end()) return it->second;
    if (!inProgress.insert(f).second) {
        // Its own walk, further up, collects it; what is found below until
        // then is provisional and is not remembered.
        metCycle = true;
        return none;
    }
    const bool outer = metCycle;
    metCycle = false;
    Reach r;
    // A variable of the function's own is nobody else's.
    auto mine = [](const Place &p) { return p.own || p.variable; };
    auto reads = [&](Value a) {
        if (Place p = placeOf(a); !mine(p)) r.reads.insert(p);
    };
    auto writes = [&](Value a) {
        if (Place p = placeOf(a); !mine(p)) r.writes.insert(p);
    };
    f.walk([&](Operation *op) {
        if (auto ld = dyn_cast<cir::LoadOp>(op)) {
            if (ld.getMemOrder() || ld.getIsVolatile()) r.flags |= evRead;
            else reads(ld.getAddr());
        } else if (auto st = dyn_cast<cir::StoreOp>(op)) {
            writes(st.getAddr());
        } else if (isa<cir::AtomicCmpXchgOp>(op)) {
            r.flags |= evCas;
        } else if (isa<cir::AtomicFetchOp, cir::AtomicXchgOp, cir::AtomicTestAndSetOp>(op)) {
            r.flags |= evRmw;
        } else if (isa<QueuePopOp>(op) || (isa<QueuePushOp>(op) && op->getNumResults())) {
            r.flags |= evPop;  // whether a queue had an element, or room
        } else if (auto c = dyn_cast<cir::CopyOp>(op)) {
            reads(c.getSrc());
            writes(c.getDst());
        } else if (isa<cir::MemCpyOp, cir::MemMoveOp>(op)) {
            writes(op->getOperand(0));
            reads(op->getOperand(1));
        } else if (isa<cir::MemSetOp, cir::SetBitfieldOp>(op)) {
            writes(op->getOperand(0));
        } else if (isa<cir::GetBitfieldOp>(op)) {
            reads(op->getOperand(0));
        } else if (auto call = dyn_cast<cir::CallOp>(op)) {
            cir::FuncOp callee = lookupCallee(call);
            if (callee && touchesOnlyItsArguments(callee))
                for (Value v : call.getOperands())
                    if (isa<cir::PointerType>(v.getType())) reads(v), writes(v);
            auto add = [&](cir::FuncOp t) {
                const Reach &below = reachOf(t);
                r.flags |= below.flags;
                r.barrier |= below.barrier;
                // Of a place the callee knows only by its type, the same
                // here: what it was handed is a pointer of this one's, a
                // variable of this one's among them, which stays in the
                // sets, and only adds.
                r.reads.insert(below.reads.begin(), below.reads.end());
                r.writes.insert(below.writes.begin(), below.writes.end());
            };
            if (callee) add(callee);
            else
                for (cir::FuncOp t : indirectCallees(call)) add(t);
        } else if (isBarrier(op)) {
            r.barrier = true;
        } else if (mayBlock(op)) {
            r.flags |= evNotRead;
        }
    });
    // A compare-and-swap reached through a function of the program's own
    // (anything but the standard library's atomics).
    if ((r.flags & evCas) && !isAtomicLibrary(f)) r.flags |= evHelperCas;
    inProgress.erase(f);
    const bool cycle = metCycle;
    metCycle = outer || metCycle;
    // Within a cycle the answer is provisional; it is asked again.
    if (cycle) return provisional = std::move(r);
    return reaches[f] = std::move(r);
}

// Whether the scope stores a constant into a slot: the expected value of a
// compare-and-swap that the loop resets each time round is a spin lock's
// test-and-set, not a retry on a value it read.
bool LoopClassifier::setsConstantInside(const Scope &sc, Value slot) {
    return llvm::any_of(sc.writers, [&](Operation *w) {
        auto st = dyn_cast<cir::StoreOp>(w);
        return st && st.getAddr() == slot && st.getValue().getDefiningOp<cir::ConstantOp>();
    });
}

// Whether the object of a compare-and-swap can be written by no other
// thread: a thread_local global, or a local variable whose address goes
// nowhere (LoopPaths::escapes).
bool LoopClassifier::singleWriter(Value object) {
    if (!object) return false;
    Value root = object;
    for (;;) {
        root = traceToLocalRoot(root);
        if (auto up = root.getDefiningOp<cir::BaseClassAddrOp>()) {
            root = up.getDerivedAddr();
            continue;
        }
        break;
    }
    if (auto gg = root.getDefiningOp<cir::GetGlobalOp>()) {
        auto g = module.lookupSymbol<cir::GlobalOp>(gg.getName());
        return g && g.getTlsModel().has_value();
    }
    auto slot = root.getDefiningOp<cir::AllocaOp>();
    return slot && !paths.escapes(slot);
}

// ---- The slice.

// Whether a place is a constant global.
bool LoopClassifier::constantPlace(const Place &p) {
    if (!p.object || p.variable) return false;
    auto g = module.lookupSymbol<cir::GlobalOp>(cast<StringAttr>(Attribute::getFromOpaquePointer(p.object)));
    return g && g.getConstant();
}

bool LoopClassifier::Scope::contains(Operation *op) const {
    return llvm::any_of(roots, [&](Operation *r) { return r->isAncestor(op); });
}

LoopClassifier::Scope LoopClassifier::scopeOf(llvm::ArrayRef<Operation *> roots) {
    Scope sc;
    sc.roots.assign(roots.begin(), roots.end());
    for (Operation *r : roots)
        r->walk([&](Operation *op) {
            if (isa<cir::StoreOp, cir::CopyOp, cir::MemCpyOp, cir::MemMoveOp, cir::MemSetOp, cir::SetBitfieldOp,
                    cir::CallOp, cir::AtomicCmpXchgOp, cir::AtomicXchgOp, cir::AtomicFetchOp, QueuePopOp>(op))
                sc.writers.push_back(op);
            if (sc.barrier) return;
            if (isBarrier(op)) sc.barrier = op;
            else if (auto c = dyn_cast<cir::CallOp>(op))
                if (reachOf(lookupCallee(c)).barrier) sc.barrier = op;
        });
    return sc;
}

bool LoopClassifier::mayWrite(Operation *w, const Place &p) {
    auto at = [&](Value a) { return mayOverlap(placeOf(a), p); };
    if (auto st = dyn_cast<cir::StoreOp>(w)) return at(st.getAddr());
    if (isa<cir::CopyOp, cir::MemCpyOp, cir::MemMoveOp, cir::MemSetOp, cir::SetBitfieldOp, cir::AtomicCmpXchgOp,
            cir::AtomicXchgOp, cir::AtomicFetchOp>(w))
        return at(w->getOperand(0));
    if (auto pop = dyn_cast<QueuePopOp>(w)) return pop.getOut() && at(pop.getOut());
    auto call = dyn_cast<cir::CallOp>(w);
    if (!call) return false;
    if (const AtomicCall a = atomicCall(call)) {
        if (a.object == 1 && at(call.getOperand(0))) return true;  // a result through a return slot
        return (a.kind == AtomicCall::Cas && at(call.getOperand(a.expected))) ||
               (a.kind != AtomicCall::Load && at(call.getOperand(a.object)));
    }
    llvm::SmallVector<cir::FuncOp, 4> targets;
    if (cir::FuncOp callee = lookupCallee(call)) targets.push_back(callee);
    else targets = indirectCallees(call);
    // A variable whose address goes nowhere is written by a callee only
    // through what the call hands it.
    if (p.own) {
        const bool handed = llvm::any_of(call.getOperands(), [&](Value v) {
            return isa<cir::PointerType>(v.getType()) && placeOf(v).own == p.own;
        });
        if (!handed) return false;
    }
    Place seen = p;
    seen.own = cir::AllocaOp();
    seen.object = p.own ? nullptr : p.object;
    for (cir::FuncOp t : targets) {
        if (t.getBody().empty()) {
            if (!touchesOnlyItsArguments(t)) continue;  // counted as blocking where it is called
            for (Value v : call.getOperands())
                if (isa<cir::PointerType>(v.getType()) && at(v)) return true;
            continue;
        }
        for (const Place &q : reachOf(t).writes)
            if (mayOverlap(q, seen)) return true;
    }
    return false;
}

void LoopClassifier::noteAll(Evidence &ev, unsigned flags, Operation *op, bool constant, bool residual) {
    if (flags & evCas) {
        if (residual) return;
        note(ev, constant ? evConstCas : evCas, op);
    }
    for (unsigned f : {evHelperCas, evRead, evRmw, evPop, evNotRead})
        if (flags & f) note(ev, f, op);
}

// What a call answers, and what it writes, depends on: whatever its callee
// reads, and what it is handed.
void LoopClassifier::called(const Scope &sc, cir::CallOp call, Evidence &ev, Seen &seen, bool residual) {
    if (!seen.writers.insert(call).second) return;
    llvm::SmallVector<cir::FuncOp, 4> targets;
    cir::FuncOp callee = lookupCallee(call);
    if (callee) targets.push_back(callee);
    else targets = indirectCallees(call);
    unsigned flags = 0;
    std::set<Place> reads;
    for (cir::FuncOp t : targets) {
        const Reach &r = reachOf(t);
        flags |= r.flags;
        reads.insert(r.reads.begin(), r.reads.end());
    }
    if (!callee && (flags & evCas)) flags |= evHelperCas;
    bool constant = false;
    if (flags & evCas) {
        // What a compare-and-swap found is the retry's to judge.
        if (residual) return;
        // compare_exchange(expected, desired) is handed the expected
        // value's variable; one the loop resets to a constant is a
        // test-and-set.
        for (Value a : call.getArgOperands())
            if (a.getDefiningOp<cir::AllocaOp>() && setsConstantInside(sc, a)) constant = true;
        if (!ev.casObject && call.getNumOperands() > 0) ev.casObject = call.getOperand(0);
    }
    noteAll(ev, flags, call, constant, residual);
    for (Value a : call.getArgOperands()) {
        slice(sc, a, ev, seen, residual);
        if (isa<cir::PointerType>(a.getType())) contents(sc, a, ev, seen, residual);
    }
    for (const Place &p : reads) contentsOf(sc, p, ev, seen, residual);
}

// What a write of the scope's gave a place it may have written.
void LoopClassifier::written(const Scope &sc, Operation *w, Evidence &ev, Seen &seen, bool residual) {
    control(sc, w, ev, seen, residual);
    if (auto call = dyn_cast<cir::CallOp>(w)) return called(sc, call, ev, seen, residual);
    if (!seen.writers.insert(w).second) return;
    if (isa<QueuePopOp>(w)) return note(ev, evPop, w);
    if (isa<cir::AtomicXchgOp, cir::AtomicFetchOp>(w)) return note(ev, evRmw, w);
    if (isa<cir::AtomicCmpXchgOp>(w)) {
        if (!residual) note(ev, evCas, w);
        return;
    }
    for (Value v : w->getOperands()) slice(sc, v, ev, seen, residual);
    if (isa<cir::CopyOp, cir::MemCpyOp, cir::MemMoveOp>(w)) contents(sc, w->getOperand(1), ev, seen, residual);
}

void LoopClassifier::contentsOf(const Scope &sc, const Place &p, Evidence &ev, Seen &seen, bool residual) {
    if (!p.own && !seen.places.insert(p).second) return;
    if (!p.own && sc.barrier && !constantPlace(p)) note(ev, evRead, sc.barrier);
    for (Operation *w : sc.writers)
        if (mayWrite(w, p)) written(sc, w, ev, seen, residual);
}

void LoopClassifier::contents(const Scope &sc, Value address, Evidence &ev, Seen &seen, bool residual) {
    if (!seen.contents.insert(address).second) return;
    contentsOf(sc, placeOf(address), ev, seen, residual);
}

void LoopClassifier::control(const Scope &sc, Operation *op, Evidence &ev, Seen &seen, bool residual) {
    for (Operation *p = op->getParentOp(); p && !llvm::is_contained(sc.roots, p) && sc.contains(p);
         p = p->getParentOp()) {
        if (!seen.control.insert(p).second) return;
        if (auto i = dyn_cast<cir::IfOp>(p)) slice(sc, i.getCondition(), ev, seen, residual);
        else if (auto t = dyn_cast<cir::TernaryOp>(p)) slice(sc, t.getCond(), ev, seen, residual);
        else if (auto sw = dyn_cast<cir::SwitchOp>(p)) {
            slice(sc, sw.getCondition(), ev, seen, residual);
            // What a break skips depends on the break's condition.
            sw.walk([&](cir::BreakOp b) {
                Operation *q = b->getParentOp();
                while (q != p && !isa<cir::SwitchOp, cir::LoopOpInterface>(q)) q = q->getParentOp();
                if (q == p) control(sc, b, ev, seen, residual);
            });
        } else if (auto l = dyn_cast<cir::LoopOpInterface>(p)) {
            // Inside another loop: how often that one goes round.
            l.getCond().walk([&](cir::ConditionOp c) { slice(sc, c.getCondition(), ev, seen, residual); });
            p->walk([&](Operation *b) {
                if (isa<cir::BreakOp, cir::ContinueOp>(b)) control(sc, b, ev, seen, residual);
            });
        }
    }
}

// The backward slice of v inside the scope, collecting what it depends on.
void LoopClassifier::slice(const Scope &sc, Value v, Evidence &ev, Seen &seen, bool residual) {
    if (!v || !seen.values.insert(v).second) return;
    if (auto a = dyn_cast<BlockArgument>(v)) {
        // A parameter of a function that calls itself: what the call hands
        // it. Any other is the same each time round.
        auto f = dyn_cast_or_null<cir::FuncOp>(a.getOwner()->getParentOp());
        if (f && a.getOwner() == &f.getBody().front())
            for (cir::CallOp c : sc.again)
                if (lookupCallee(c) == f && a.getArgNumber() < c.getNumOperands()) {
                    Value handed = c.getOperand(a.getArgNumber());
                    slice(sc, handed, ev, seen, residual);
                    if (isa<cir::PointerType>(handed.getType())) contents(sc, handed, ev, seen, residual);
                }
        return;
    }
    Operation *def = v.getDefiningOp();
    // A value from before the loop is the same each time round.
    if (!sc.contains(def) || isa<cir::AllocaOp>(def)) return;
    if (auto ld = dyn_cast<cir::LoadOp>(def)) {
        if (ld.getMemOrder() || ld.getIsVolatile()) note(ev, evRead, ld);
        control(sc, ld, ev, seen, residual);
        // Which place it reads, and what the loop stored there.
        slice(sc, ld.getAddr(), ev, seen, residual);
        contents(sc, ld.getAddr(), ev, seen, residual);
        return;
    }
    if (auto cas = dyn_cast<cir::AtomicCmpXchgOp>(def)) {
        if (residual) return;
        Value expected = cas.getExpected();
        bool constant = expected.getDefiningOp<cir::ConstantOp>() != nullptr;
        if (auto ld = expected.getDefiningOp<cir::LoadOp>()) constant |= setsConstantInside(sc, ld.getAddr());
        note(ev, constant ? evConstCas : evCas, cas);
        if (!ev.casObject) ev.casObject = cas.getPtr();
        return;
    }
    if (isa<cir::AtomicFetchOp, cir::AtomicXchgOp, cir::AtomicTestAndSetOp>(def)) return note(ev, evRmw, def);
    if (isa<QueuePopOp>(def)) return note(ev, evPop, def);
    // A push that may decline (a bounded queue's try_push): whether there
    // was room, which another thread's pop makes.
    if (isa<QueuePushOp>(def)) return note(ev, evPop, def);
    if (auto call = dyn_cast<cir::CallOp>(def)) {
        control(sc, call, ev, seen, residual);
        return called(sc, call, ev, seen, residual);
    }
    // Any other operation of the program's own must be one that is read.
    if (mayBlock(def)) note(ev, evNotRead, def);
    if (isa<cir::GetBitfieldOp>(def)) contents(sc, def->getOperand(0), ev, seen, residual);
    // Its operands, and what its regions yield (a ternary, which is how &&
    // and || are spelled).
    for (Value o : def->getOperands()) slice(sc, o, ev, seen, residual);
    for (Region &r : def->getRegions())
        r.walk([&](cir::YieldOp y) {
            for (Value o : y.getOperands()) slice(sc, o, ev, seen, residual);
        });
}

// ---- The verdict.

// Why a loop whose exit depends on this waits.
LoopClass LoopClassifier::waits(const Evidence &ev) {
    LoopClass c;
    c.kind = LoopKind::Wait;
    if ((ev.flags & evCas) && !(ev.flags & (evConstCas | evHelperCas))) {
        c.evidence = ev.cas;
        c.why = "retries a compare-and-swap whose expected value is not, unmodified, the value just read from the "
                "location: it goes on failing until another thread writes the value it wants";
        return c;
    }
    Operation *e = (ev.flags & (evConstCas | evHelperCas)) ? ev.cas
                   : (ev.flags & evRead)                   ? ev.read
                   : (ev.flags & evRmw)                    ? ev.rmw
                                                           : ev.notRead;
    const char *what = (ev.flags & evConstCas)    ? "a compare-and-swap of an expected value it sets itself, a spin lock"
                       : (ev.flags & evHelperCas) ? "a compare-and-swap inside a helper, which the check cannot tell "
                                                    "from a spin lock's test-and-set"
                       : (ev.flags & evRead) && isBarrier(ev.read)
                           ? "memory of others', plainly, with a barrier in the loop that says it changes"
                       : (ev.flags & evRead)      ? "an atomic or volatile load"
                       : (ev.flags & evRmw)       ? "an exchange or a fetch-and-op"
                                                  : "an operation the check does not read";
    c.why = std::string("spins until another thread changes what it reads (") + what + "): it waits for another thread";
    c.evidence = e;
    return c;
}

LoopClass LoopClassifier::decide(const Evidence &ev, const PathVerdict &p) {
    LoopClass c;
    c.evidence = (ev.flags & evCas) ? ev.cas : ev.read ? ev.read : ev.rmw ? ev.rmw : ev.pop;
    if (p.finite && !p.byOthers) {
        c.kind = LoopKind::Unknown;
        c.why = p.chain ? "goes round at most as often as a list has links: finite if the list has an end, which is "
                          "assumed of one tested for null"
                        : "goes round at most as often as a counter of its own allows: finite, with no bound read";
        return c;
    }
    if (p.finite) {
        if ((ev.flags & evCas) && !(ev.flags & ~evCas) && singleWriter(ev.casObject)) {
            c.kind = LoopKind::SingleWriter;
            c.trips = Count::one();
            c.why = "retries a compare-and-swap on a location no other thread writes, so it never fails";
            return c;
        }
        c.kind = LoopKind::Retry;
        c.why = (ev.flags & (evCas | evConstCas | evHelperCas))
                    ? "retries a compare-and-swap that fails only when another thread changed the location: lock-free"
                    : "goes round again only when another thread changed what it read: lock-free";
        if (p.chain)
            c.why = "goes round again only when another thread changed what it read, or to go one link further along a "
                    "chain: lock-free if the chain has an end, which is assumed of one tested for null";
        return c;
    }
    if ((ev.flags & evPop) && !(ev.flags & (evCas | evConstCas | evHelperCas))) {
        c.kind = LoopKind::Dual;
        c.why = "waits for an element of a queue, or for room in one: a dual wait, for data, not for an operation in "
                "progress";
        c.evidence = ev.pop;
        return c;
    }
    return waits(ev);
}

// Whether the step of a for is signed arithmetic, whose overflow is
// undefined.
static bool stepsWithoutWrap(cir::ForOp f) {
    bool wraps = false, steps = false;
    f.getStep().walk([&](Operation *op) {
        if (auto i = dyn_cast<cir::IncOp>(op)) steps = true, wraps |= !i.getNoSignedWrap();
        if (auto a = dyn_cast<cir::AddOp>(op)) steps = true, wraps |= !a.getNoSignedWrap();
    });
    return steps && !wraps;
}

LoopClass LoopClassifier::classify(Operation *loop) {
    if (!isa<cir::LoopOpInterface>(loop)) return {};
    if (auto it = classes.find(loop); it != classes.end()) return it->second;
    return classes[loop] = read(loop);
}

LoopClass LoopClassifier::read(Operation *loop) {
    const Scope sc = scopeOf(loop);
    if (auto f = dyn_cast<cir::ForOp>(loop)) {
        Count trips = loopTrips(f);
        // A bound that is a variable the loop, or what it calls, may write
        // is no bound.
        bool fixed = true;
        if (auto l = countedLoop(f); l && !trips.isUnbounded()) {
            const Place bound = placeOf(l->bound.getAddr());
            fixed = llvm::none_of(sc.writers, [&](Operation *w) { return mayWrite(w, bound); });
            // Nor is one that a counter may equal and go on from: the
            // largest number there is, where going past it is defined.
            if (l->inclusive && !stepsWithoutWrap(f)) fixed = false;
        }
        if (!trips.isUnbounded() && fixed) {
            LoopClass c;
            c.kind = LoopKind::Counted;
            c.trips = trips;
            c.why = "runs " + trips.str() + " times at most";
            return c;
        }
    }
    Evidence ev;
    bool none = false;
    exits(sc, loop, ev, /*residual=*/false, none);
    if (none) {
        // No exit: it never completes. What its body polls says whether it
        // waits for data or for another thread on the way.
        Evidence body;
        Seen seen;
        loop->walk([&](Operation *op) {
            if (auto i = dyn_cast<cir::IfOp>(op)) slice(sc, i.getCondition(), body, seen, false);
            else if (auto sw = dyn_cast<cir::SwitchOp>(op)) slice(sc, sw.getCondition(), body, seen, false);
        });
        LoopClass c;
        c.kind = LoopKind::Forever;
        c.why = (body.flags & evPop) ? "polls a queue in a loop it never leaves: a wait for data that never ends"
                : body.flags         ? "spins, in a loop it never leaves, on what other threads write"
                                     : "never leaves the loop: the path does not complete";
        c.evidence = (body.flags & evPop) ? body.pop : nullptr;
        return c;
    }
    if (!ev.flags) {
        LoopClass c;
        c.why = "depends only on the thread's own data: finite, with no bound read";
        return c;
    }
    const PathVerdict p = paths.ofLoop(loop);
    LoopClass c = decide(ev, p);
    if (c.kind == LoopKind::Wait && p.searches) {
        c.why = "goes along a chain of links for what other threads write there: a test for null does not say that "
                "the chain is no circle, and round one it waits for them; count the steps against the number of "
                "elements";
        return c;
    }
    if (c.kind == LoopKind::Unknown && p.counter) {
        // Counted, from where the variable starts.
        if (auto first = constantBefore(loop, cast<cir::AllocaOp>(p.counter))) {
            const __int128 span = (p.step > 0 ? static_cast<__int128>(p.bound) - *first
                                              : static_cast<__int128>(*first) - p.bound) + (p.inclusive ? 1 : 0);
            const __int128 by = p.step > 0 ? p.step : -static_cast<__int128>(p.step);
            // One more: a test at the end runs the body before it.
            c.kind = LoopKind::Counted;
            c.trips = Count::constant(1 + (span > 0 ? static_cast<uint64_t>((span + by - 1) / by) : 0));
            c.why = "runs " + c.trips.str() + " times at most";
        }
    }
    if (c.kind == LoopKind::Wait && (ev.flags & evCas) && !(ev.flags & (evConstCas | evHelperCas))) {
        // What the exits depend on besides the compare-and-swap, and what
        // decides whether it continues past it: a test-and-test-and-set
        // reads that the word is held.
        Evidence rest;
        bool unused = false;
        exits(sc, loop, rest, /*residual=*/true, unused);
        if (rest.flags) {
            c.why = "retries a compare-and-swap only when what it read says the location is free, and otherwise "
                    "skips it: it waits on the value it read, as a spin lock does";
            c.evidence = rest.read ? rest.read : rest.rmw ? rest.rmw : c.evidence;
        }
    }
    return c;
}

void LoopClassifier::exits(const Scope &sc, Operation *loop, Evidence &ev, bool residual, bool &none) {
    auto iface = cast<cir::LoopOpInterface>(loop);
    Seen seen;
    // The condition; a constant true one is no exit.
    bool always = false;
    iface.getCond().walk([&](cir::ConditionOp cond) {
        Value v = cond.getCondition();
        if (auto k = v.getDefiningOp<cir::ConstantOp>())
            if (auto b = dyn_cast<cir::BoolAttr>(k.getValue()); b && b.getValue()) always = true;
        slice(sc, v, ev, seen, residual);
    });
    // A break out of this loop, a return from inside it, and a continue of
    // it, under the conditions of the ifs, switches and loops around them.
    bool leaves = false;
    loop->walk([&](Operation *op) {
        if (!isa<cir::BreakOp, cir::ReturnOp, cir::ContinueOp>(op)) return;
        if (isa<cir::BreakOp, cir::ContinueOp>(op)) {
            Operation *p = op->getParentOp();
            // A break inside a switch leaves the switch, not the loop.
            while (p && !isa<cir::LoopOpInterface>(p) && !(isa<cir::BreakOp>(op) && isa<cir::SwitchOp>(p)))
                p = p->getParentOp();
            if (p != loop) return;
        }
        if (!isa<cir::ContinueOp>(op)) leaves = true;
        control(sc, op, ev, seen, residual);
    });
    none = always && !leaves;
}

// ---- Recursion.

void LoopClassifier::findCycles() {
    haveCycles = true;
    // Tarjan's, over the calls whose targets are known, with a stack of its
    // own.
    llvm::DenseMap<Operation *, unsigned> index, low;
    llvm::DenseSet<Operation *> onStack;
    llvm::SmallVector<Operation *> stack;
    llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 4>> calls;
    llvm::DenseSet<Operation *> selfCalls;
    for (cir::FuncOp f : module.getOps<cir::FuncOp>()) {
        if (f.getBody().empty()) continue;
        auto &out = calls[f];
        f.walk([&](cir::CallOp c) {
            llvm::SmallVector<cir::FuncOp, 4> ts;
            if (cir::FuncOp t = lookupCallee(c)) ts.push_back(t);
            else ts = indirectCallees(c);
            for (cir::FuncOp t : ts) {
                if (t.getBody().empty()) continue;
                if (t == f) selfCalls.insert(f);
                out.push_back(t);
            }
        });
    }
    unsigned next = 0;
    struct Frame {
        Operation *f;
        size_t i;
    };
    for (cir::FuncOp root : module.getOps<cir::FuncOp>()) {
        if (root.getBody().empty() || index.count(root)) continue;
        llvm::SmallVector<Frame> work{{root, 0}};
        index[root] = low[root] = next++;
        stack.push_back(root);
        onStack.insert(root);
        while (!work.empty()) {
            Operation *f = work.back().f;
            auto &out = calls[f];
            if (work.back().i < out.size()) {
                Operation *t = out[work.back().i++];
                if (!index.count(t)) {
                    index[t] = low[t] = next++;
                    stack.push_back(t);
                    onStack.insert(t);
                    work.push_back({t, 0});
                } else if (onStack.contains(t)) {
                    low[f] = std::min(low[f], index[t]);
                }
                continue;
            }
            work.pop_back();
            if (!work.empty()) low[work.back().f] = std::min(low[work.back().f], low[f]);
            if (low[f] != index[f]) continue;
            llvm::SmallVector<Operation *, 2> members;
            for (;;) {
                Operation *m = stack.pop_back_val();
                onStack.erase(m);
                members.push_back(m);
                if (m == f) break;
            }
            if (members.size() == 1 && !selfCalls.contains(f)) continue;
            for (Operation *m : members) cycleOf[m] = cycles.size();
            cycles.push_back(std::move(members));
        }
    }
}

std::optional<LoopClass> LoopClassifier::classifyRecursion(cir::CallOp call) {
    if (!haveCycles) findCycles();
    auto from = cycleOf.find(call->getParentOfType<cir::FuncOp>());
    if (from == cycleOf.end()) return std::nullopt;
    auto again = [&](cir::CallOp c) {
        llvm::SmallVector<cir::FuncOp, 4> ts;
        if (cir::FuncOp t = lookupCallee(c)) ts.push_back(t);
        else ts = indirectCallees(c);
        return llvm::any_of(ts, [&](cir::FuncOp t) {
            auto it = cycleOf.find(t);
            return it != cycleOf.end() && it->second == from->second;
        });
    };
    if (!again(call)) return std::nullopt;
    if (auto it = cycleClass.find(from->second); it != cycleClass.end()) return it->second;
    const auto &members = cycles[from->second];
    Scope sc = scopeOf(members);
    for (Operation *m : members)
        m->walk([&](cir::CallOp c) {
            if (again(c)) sc.again.push_back(c);
        });
    // What decides whether it calls again: the conditions around the call,
    // and those under which it returns, or leaves a loop, before it.
    Evidence ev;
    Seen seen;
    for (Operation *m : members)
        m->walk([&](Operation *op) {
            if (auto c = dyn_cast<cir::CallOp>(op); c && llvm::is_contained(sc.again, c))
                control(sc, op, ev, seen, false);
            if (isa<cir::ReturnOp>(op)) control(sc, op, ev, seen, false);
        });
    LoopClass c;
    if (!ev.flags) {
        c.why = "calls itself again as its own data decide: finite, with no bound read";
    } else {
        PathVerdict p;
        if (members.size() == 1) p = paths.ofRecursion(cast<cir::FuncOp>(members.front()));
        c = decide(ev, p);
        if (c.kind == LoopKind::Wait || c.kind == LoopKind::Dual)
            c.why = "calls itself again, and what decides whether it does is what other threads write: it " + c.why;
    }
    return cycleClass[from->second] = c;
}

LoopClass LoopClassifier::classifyGoto(cir::GotoOp go) {
    auto f = go->getParentOfType<cir::FuncOp>();
    Evidence ev;
    noteAll(ev, reachOf(f).flags & ~evHelperCas, go, /*constant=*/false, /*residual=*/false);
    if (!ev.flags) {
        LoopClass c;
        c.why = "depends only on the thread's own data: finite, with no bound read";
        return c;
    }
    LoopClass c = decide(ev, PathVerdict{});
    // The function's own code is all a goto can loop over: a retry is not
    // read through one, and any synchronisation in reach makes it a wait.
    if (ev.flags & evCas) {
        c.kind = LoopKind::Wait;
        c.why = "jumps by goto in a function that synchronises, which the check cannot read as a loop: counted as "
                "a wait";
    } else if (c.kind == LoopKind::Wait) {
        c.why = "jumps by goto in a function that reads what other threads write, which the check cannot read as a "
                "loop: counted as a wait";
    } else if (c.kind == LoopKind::Dual) {
        c.why = "jumps by goto in a function that pops a queue, which the check cannot read as a loop: counted as a "
                "dual wait";
    }
    return c;
}

} // namespace mlir::wtc

// ---------------------------------------------------------------------------
// Composing a path

namespace mlir::wtc {

PathComposer::PathComposer(ModuleOp module) : module(module), classifier(module), elements(module) {
    module.walk([&](Operation *op) {
        if (auto id = op->getAttrOfType<IntegerAttr>(kQueueIdAttrName))
            if (op->hasAttr(kTopologyAttrName)) roots.try_emplace(id.getInt(), op);
        if (auto pop = dyn_cast<QueuePopOp>(op))
            if (pop.getBorrowed() && pop.getImpl() == Impl::spsc_inline && pop.getOut())
                ownerlessSlots.insert(pop.getOut());
    });
}

ThreadCounts PathComposer::countsOf(Operation *op) const {
    auto id = op->getAttrOfType<IntegerAttr>("queue_id");
    if (!id) return ThreadCounts::unknown();
    Operation *root = roots.lookup(id.getInt());
    if (!root) return ThreadCounts::unknown();
    ThreadCounts c;
    if (auto p = root->getAttrOfType<StringAttr>(kProducersCountAttrName)) c.producers = Count::parse(p.getValue());
    if (auto k = root->getAttrOfType<StringAttr>(kConsumersCountAttrName)) c.consumers = Count::parse(k.getValue());
    return c;
}

std::string PathComposer::queueName(Operation *op) const {
    auto id = op->getAttrOfType<IntegerAttr>("queue_id");
    Operation *root = id ? roots.lookup(id.getInt()) : nullptr;
    if (!root) return "its queue";
    if (auto n = root->getAttrOfType<StringAttr>(kQueueNameAttrName)) return n.getValue().str();
    if (auto g = dyn_cast<cir::GlobalOp>(root)) return "@" + g.getSymName().str();
    if (auto a = dyn_cast<cir::AllocaOp>(root)) return "'" + a.getName().str() + "'";
    return "its queue";
}

PathProgress PathComposer::blocked(Operation *at, Level level, std::string why) {
    PathProgress p;
    p.level = level;
    p.bound = p.amortised = Bound::none();
    p.weakest = at;
    p.weakWhy = std::move(why);
    return p;
}

PathProgress PathComposer::seq(PathProgress a, const PathProgress &b) {
    if (b.level < a.level || (!a.weakest && b.weakest)) {
        a.weakest = b.weakest;
        a.weakWhy = b.weakWhy;
    }
    a.level = std::min(a.level, b.level);
    a.partial |= b.partial;
    a.bound = a.bound.plus(b.bound);
    a.amortised = a.amortised.plus(b.amortised);
    if (static_cast<int>(b.alloc.kind) > static_cast<int>(a.alloc.kind)) a.alloc = b.alloc;
    a.kernel = std::max(a.kernel, b.kernel);
    a.firstUse |= b.firstUse;
    for (const std::string &c : b.counts)
        if (!llvm::is_contained(a.counts, c)) a.counts.push_back(c);
    return a;
}

PathProgress PathComposer::alt(PathProgress a, const PathProgress &b) {
    PathProgress r = seq(a, b);
    r.bound = a.bound.max(b.bound);
    r.amortised = a.amortised.max(b.amortised);
    return r;
}

PathProgress PathComposer::region(Region &r) {
    PathProgress p;
    // A region of several blocks has control flow its operations do not
    // show (a goto): every block may run, and the gotos are read as loops
    // where they are met.
    for (Block &b : r)
        for (Operation &o : b) p = seq(p, op(&o));
    return p;
}

PathProgress PathComposer::enter(cir::FuncOp f) {
    if (auto it = memo.find(f); it != memo.end()) return it->second;
    if (!inProgress.insert(f).second) {
        // A recursion: its level is the one its own walk finds further up,
        // and how deep it goes is not read. What is composed below until
        // that walk ends is provisional and is not remembered.
        metCycle = true;
        PathProgress p;
        p.bound = p.amortised = Bound::finite("a recursion");
        return p;
    }
    const bool outer = metCycle;
    metCycle = false;
    PathProgress p = region(f.getBody());
    inProgress.erase(f);
    if (!metCycle) memo[f] = p;
    metCycle = outer || metCycle;
    return p;
}

PathProgress PathComposer::call(cir::CallOp c) {
    // A call by which the function calls itself again is a loop, and its
    // level the loop's.
    if (auto r = classifier.classifyRecursion(c);
        r && (r->kind == LoopKind::Wait || r->kind == LoopKind::Dual || r->kind == LoopKind::Retry))
        return blocked(c, r->kind == LoopKind::Dual ? Level::blocking_sf : LoopClassifier::levelOf(*r), r->why);
    llvm::SmallVector<cir::FuncOp, 4> targets;
    if (cir::FuncOp callee = lookupCallee(c)) {
        // A member of the shared_ptr a borrowed pop of an inline queue
        // returns: it owns nothing, and its members free nothing.
        if (c.getNumOperands() > 0) {
            Value self = c.getOperand(0);
            while (auto up = self.getDefiningOp<cir::BaseClassAddrOp>()) self = up.getDerivedAddr();
            if (ownerlessSlots.contains(self)) return PathProgress{};
        }
        targets.push_back(callee);
    } else {
        targets = indirectCallees(c);
        if (targets.empty())
            return blocked(c, Level::blocking_df, "makes an indirect call whose target is not known here");
    }
    std::optional<PathProgress> out;
    for (cir::FuncOp t : targets) {
        PathProgress p;
        if (std::optional<SemanticOpKind> hook = recycleHook(t)) {
            // A recycling hook answers for itself (Blocking.h). A take or a
            // give is wait-free in at most three steps on shared memory:
            // the other side's count, read only when its own copy says the
            // pool is empty or full, the slot, and its own count published.
            // A fill builds the pool, with the allocator.
            if (*hook == SemanticOpKind::QueueRecycleFill) {
                p = blocked(c, Level::blocking_df, "builds a queue's recycling pool, which calls the allocator");
                p.alloc = Alloc::always();
            } else {
                p.bound = p.amortised = Bound::constant(3);
            }
        } else if (t.getBody().empty() || cir::isInterposableLinkage(t.getLinkage())) {
            if (auto ext = externalBlocking(t)) {
                if (ext->kind == BlockingKind::MayThrow) continue;
                p = blocked(c, Level::blocking_df, ext->what);
                if (ext->kind == BlockingKind::Allocates) p.alloc = Alloc::always();
            }
        } else {
            p = enter(t);
        }
        out = out ? alt(*out, p) : p;
    }
    return out ? *out : PathProgress{};
}

PathProgress PathComposer::loop(Operation *l) {
    // The condition runs once more than the body and the step.
    auto iface = cast<cir::LoopOpInterface>(l);
    PathProgress cond = region(iface.getCond()), rest;
    for (Region &r : l->getRegions())
        if (&r != &iface.getCond()) rest = seq(rest, region(r));
    PathProgress body = seq(cond, rest);
    const LoopClass c = classifier.classify(l);
    switch (c.kind) {
    case LoopKind::Counted:
    case LoopKind::SingleWriter: {
        PathProgress p = body;
        p.bound = rest.bound.times(c.trips, "a loop's bound").plus(cond.bound.times(c.trips + Count::one(), "a loop's bound"));
        p.amortised =
            rest.amortised.times(c.trips, "a loop's bound").plus(cond.amortised.times(c.trips + Count::one(), "a loop's bound"));
        if (!p.bound.isPoly() && !p.weakest) {
            p.weakest = l;
            p.weakWhy = c.why;
        }
        return p;
    }
    case LoopKind::Retry:
    case LoopKind::Wait:
    case LoopKind::Forever: {
        PathProgress p = seq(body, blocked(l, LoopClassifier::levelOf(c), c.why));
        p.bound = p.amortised = Bound::none();
        return p;
    }
    case LoopKind::Dual: {
        // A wait for data: the request; each attempt takes the body's steps.
        PathProgress p = body;
        p.partial = true;
        if (!p.weakest) {
            p.weakest = l;
            p.weakWhy = c.why;
        }
        return p;
    }
    case LoopKind::Unknown: {
        PathProgress p = body;
        const bool none = body.bound.isPoly() && body.bound.terms.empty();
        if (!none) {
            p.bound = body.bound.isPoly() ? Bound::finite("a loop over the thread's own data") : body.bound;
            p.amortised = p.bound;
            if (!p.weakest) {
                p.weakest = l;
                p.weakWhy = c.why;
            }
        }
        return p;
    }
    }
    return body;
}

PathProgress PathComposer::op(Operation *o) {
    if (auto p = dyn_cast<ProgressOpInterface>(o)) {
        const ThreadCounts counts = countsOf(o);
        ProgressSpec s = p.getProgressSpec(counts);
        PathProgress r;
        r.level = s.level;
        r.partial = s.partial;
        r.bound = s.level == Level::wait_free ? s.bound.substitute(counts) : Bound::none();
        r.amortised = s.amortised.kind == Bound::Kind::None ? r.bound : s.amortised.substitute(counts);
        r.alloc = s.alloc;
        r.kernel = s.kernel;
        r.firstUse = s.firstUse;
        if (s.level < Level::wait_free || s.partial || !s.bound.isPoly()) {
            r.weakest = o;
            r.weakWhy = !s.reason.empty() ? s.reason
                        : s.bound.isPoly() || s.level < Level::wait_free ? std::string(describeLevel(s.level))
                                                                          : "its bound is " + s.bound.str();
        }
        if (s.bound.dependsOnCounts() || s.amortised.dependsOnCounts()) {
            const std::string q = queueName(o);
            if (s.bound.terms.end() != llvm::find_if(s.bound.terms, [](const Term &t) { return t.np; }) ||
                llvm::any_of(s.amortised.terms, [](const Term &t) { return t.np; }))
                r.counts.push_back("np = " + counts.producers.str() + " for " + q);
            if (llvm::any_of(s.bound.terms, [](const Term &t) { return t.nc; }) ||
                llvm::any_of(s.amortised.terms, [](const Term &t) { return t.nc; }))
                r.counts.push_back("nc = " + counts.consumers.str() + " for " + q);
        }
        // The element's own code, as calls the operation makes.
        if (s.element) {
            ElementMembers::Found found = elements.of(o, s.element);
            if (found.unknown)
                r = seq(r, blocked(o, Level::blocking_df, "runs the element's code, and its type is not known here"));
            for (cir::FuncOp f : found.funcs) {
                PathProgress m;
                if (f.getBody().empty() || cir::isInterposableLinkage(f.getLinkage())) {
                    if (auto ext = externalBlocking(f)) m = blocked(o, Level::blocking_df, ext->what);
                } else {
                    m = enter(f);
                }
                r = seq(r, m);
            }
        }
        return r;
    }
    if (isa<cir::LoopOpInterface>(o)) return loop(o);
    if (auto go = dyn_cast<cir::GotoOp>(o)) {
        const LoopClass c = classifier.classifyGoto(go);
        if (c.kind == LoopKind::Wait) return blocked(o, Level::blocking_sf, c.why);
        PathProgress p;
        p.bound = p.amortised = Bound::finite("a goto");
        p.partial = c.kind == LoopKind::Dual;
        p.weakest = o;
        p.weakWhy = c.why;
        return p;
    }
    if (auto c = dyn_cast<cir::CallOp>(o)) return call(c);
    if (auto a = dyn_cast<cir::InlineAsmOp>(o)) {
        if (onlyNonBlockingInstructions(a.getAsmString())) {
            PathProgress p;
            p.bound = p.amortised = Bound::constant(1);
            return p;
        }
        return blocked(o, Level::blocking_df, "runs inline assembly, which is not looked into");
    }
    if (isa<cir::ThrowOp, cir::AllocExceptionOp>(o))
        return blocked(o, Level::blocking_df, "throws: the C++ runtime allocates the exception and unwinds the stack");
    if (auto why = mayBlock(o)) return blocked(o, Level::blocking_df, *why);
    // One step for each atomic access.
    PathProgress p;
    if (auto ld = dyn_cast<cir::LoadOp>(o); ld && (ld.getMemOrder() || ld.getIsVolatile()))
        p.bound = p.amortised = Bound::constant(1);
    else if (auto st = dyn_cast<cir::StoreOp>(o); st && (st.getMemOrder() || st.getIsVolatile()))
        p.bound = p.amortised = Bound::constant(1);
    else if (isa<cir::AtomicCmpXchgOp, cir::AtomicFetchOp, cir::AtomicXchgOp, cir::AtomicTestAndSetOp,
                 cir::AtomicClearOp, cir::AtomicFenceOp>(o))
        p.bound = p.amortised = Bound::constant(1);
    // Alternatives: the arms of an if and of a ternary, the cases of a
    // switch (which may fall through: summed, which bounds them).
    if (isa<cir::IfOp, cir::TernaryOp>(o)) {
        std::optional<PathProgress> arms;
        for (Region &r : o->getRegions()) {
            PathProgress a = region(r);
            arms = arms ? alt(*arms, a) : a;
        }
        return arms ? seq(p, *arms) : p;
    }
    for (Region &r : o->getRegions()) p = seq(p, region(r));
    return p;
}

PathProgress PathComposer::of(cir::FuncOp f) { return enter(f); }

} // namespace mlir::wtc
