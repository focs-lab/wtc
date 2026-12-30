#include "WTC/Transforms/ThreadInstances.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/WTCOps.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"

#include "mlir/IR/SymbolTable.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

#include <functional>

using namespace mlir;
using namespace mlir::wtc;

ThreadInstanceWalk::ThreadInstanceWalk(ModuleOp module,
                                       llvm::function_ref<bool(cir::FuncOp)> relevant,
                                       unsigned cap)
    : module_(module), relevant_(relevant), cap_(cap) {}

Instance &ThreadInstanceWalk::addInstance(Instance inst) {
    reachedFuncs_.insert(inst.func.getOperation());
    // A function on a call-graph cycle runs again whenever it recurses, so
    // its accesses repeat however the call that reached it was placed. The
    // walk skips the recursive instance itself, and before this the
    // function counted as running once, which made a pair it touched cold.
    if (isRecursive(inst.func)) {
        inst.execMult = Mult::Many;
        inst.execCount = Count::unbounded();
    }
    instances_.push_back(inst);
    threadRoot_.try_emplace(inst.thread, &instances_.back());
    return instances_.back();
}

// Whether f can reach itself by calls the walk follows. Computed for every
// function at once from the call graph; recursion through any other call goes
// through an address-taken root, which already stands for many executions.
bool ThreadInstanceWalk::isRecursive(cir::FuncOp f) {
    if (!recursiveComputed_) {
        recursiveComputed_ = true;
        llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 4>> callees;
        module_.walk([&](cir::FuncOp fn) {
            if (fn.getBody().empty()) return;
            fn.walk([&](cir::CallOp call) {
                cir::FuncOp callee = lookupCallee(call);
                if (callee && !callee.getBody().empty())
                    callees[fn.getOperation()].push_back(callee.getOperation());
                if (auto it = indirectCalls_.find(call); it != indirectCalls_.end())
                    llvm::append_range(callees[fn.getOperation()], it->second);
            });
        });
        for (auto &kv : callees) {
            llvm::DenseSet<Operation *> seen;
            llvm::SmallVector<Operation *, 32> work(kv.second.begin(), kv.second.end());
            bool reaches = false;
            while (!work.empty() && !reaches) {
                Operation *g = work.pop_back_val();
                if (g == kv.first) { reaches = true; break; }
                if (!seen.insert(g).second) continue;
                for (Operation *c : callees.lookup(g)) work.push_back(c);
            }
            recursiveCache_[kv.first] = reaches;
        }
    }
    return recursiveCache_.lookup(f.getOperation());
}

unsigned ThreadInstanceWalk::instanceCount(cir::FuncOp f) const {
    unsigned n = 0;
    for (const Instance &inst : instances_) n += inst.func == f;
    return n;
}

bool ThreadInstanceWalk::runsOnce(cir::FuncOp f) const {
    const Instance *only = nullptr;
    for (const Instance &inst : instances_) {
        if (inst.func != f) continue;
        if (only) return false;
        only = &inst;
    }
    return only && only->execMult == Mult::One && only->threadMult == Mult::One &&
           !only->execUnknown;
}

// The chain of (region-holding op, region index) from the function body
// down to op.
static void regionPath(Operation *op, cir::FuncOp f,
                       llvm::SmallVectorImpl<std::pair<Operation *, unsigned>> &path) {
    for (Operation *p = op; p && p != f.getOperation(); p = p->getParentOp()) {
        Region *r = p->getParentRegion();
        Operation *holder = r ? r->getParentOp() : nullptr;
        if (!holder || holder == f.getOperation()) break;
        path.push_back({holder, r->getRegionNumber()});
    }
    std::reverse(path.begin(), path.end());
}

bool ThreadInstanceWalk::exclusive(unsigned threadA, unsigned threadB) const {
    const Instance *a = threadRoot_.lookup(threadA), *b = threadRoot_.lookup(threadB);
    if (!a || !b || !a->site || !b->site) return false;
    // The nearest instance both descend from, and the child of it on each
    // side: the two call sites to compare lie in that instance's function.
    llvm::DenseMap<const Instance *, const Instance *> childOnA;
    for (const Instance *i = a; i->parent; i = i->parent) childOnA[i->parent] = i;
    const Instance *common = nullptr, *childB = nullptr;
    for (const Instance *i = b; i->parent; i = i->parent)
        if (childOnA.count(i->parent)) { common = i->parent; childB = i; break; }
    if (!common) return false;
    // An ancestor that runs more than once runs both arms, one per run.
    if (common->execMult == Mult::Many || common->threadMult == Mult::Many || common->execUnknown)
        return false;
    // So may a function whose control flow its regions do not show: a goto
    // back to before the branch, or a setjmp that a longjmp returns to,
    // runs the branch again -- in the function itself or in any caller
    // above it, which calls it again.
    for (const Instance *i = common; i; i = i->parent)
        if (isUnstructured(i->func)) return false;
    const Instance *childA = childOnA.lookup(common);
    cir::CallOp siteA = childA->site, siteB = childB->site;
    Operation *ca = siteA.getOperation(), *cb = siteB.getOperation();
    if (ca == cb) return false;
    llvm::SmallVector<std::pair<Operation *, unsigned>, 8> pa, pb;
    regionPath(ca, common->func, pa);
    regionPath(cb, common->func, pb);

    // A loop anywhere above the fork runs both arms, one per iteration.
    auto underLoop = [](const auto &path, size_t upto) {
        for (size_t j = 0; j <= upto && j < path.size(); ++j)
            if (isa<cir::LoopOpInterface>(path[j].first)) return true;
        return false;
    };
    auto lastOf = [](Operation *holder, unsigned region) -> Operation * {
        if (region >= holder->getNumRegions()) return nullptr;
        Region &r = holder->getRegion(region);
        if (r.empty() || r.front().empty()) return nullptr;
        return &r.front().back();
    };
    // The ancestor of op that sits in the same block as `anchor`, so that
    // program order between the two can be read off the block.
    auto siblingOf = [](Operation *op, Operation *anchor) -> Operation * {
        for (Operation *p = op; p; p = p->getParentOp())
            if (p->getBlock() == anchor->getBlock()) return p;
        return nullptr;
    };

    size_t i = 0;
    for (; i < pa.size() && i < pb.size(); ++i) {
        if (pa[i].first != pb[i].first) {
            // Two cases of one switch, each ending in a break, run one or the
            // other; a case that falls through may run both.
            auto caseA = dyn_cast<cir::CaseOp>(pa[i].first), caseB = dyn_cast<cir::CaseOp>(pb[i].first);
            if (caseA && caseB && caseA->getParentOp() == caseB->getParentOp() &&
                isa<cir::SwitchOp>(caseA->getParentOp())) {
                Operation *ea = lastOf(caseA, 0), *eb = lastOf(caseB, 0);
                if (ea && eb && isa<cir::BreakOp, cir::ReturnOp>(ea) &&
                    isa<cir::BreakOp, cir::ReturnOp>(eb))
                    return !underLoop(pa, i);
            }
            return false;
        }
        if (pa[i].second == pb[i].second) continue;
        // Different regions of one op: only an if or a ternary runs exactly
        // one of them, and only outside a loop.
        return isa<cir::IfOp, cir::TernaryOp>(pa[i].first) && !underLoop(pa, i);
    }
    // One site sits under an if the other is not under. They exclude each
    // other if that arm returns from the function and the other site comes
    // after the if: `if (c) { spawn(w); return; } spawn(w);`.
    const bool aDeeper = pa.size() > pb.size();
    const auto &longer = aDeeper ? pa : pb;
    Operation *other = aDeeper ? cb : ca;
    if (i < longer.size() && isa<cir::IfOp>(longer[i].first) && !underLoop(longer, i)) {
        Operation *ifOp = longer[i].first;
        Operation *end = lastOf(ifOp, longer[i].second);
        Operation *after = siblingOf(other, ifOp);
        if (end && isa<cir::ReturnOp>(end) && after && after != ifOp && ifOp->isBeforeInBlock(after))
            return true;
    }
    return false;
}

bool ThreadInstanceWalk::bothConditional(unsigned threadA, unsigned threadB) const {
    const Instance *a = threadRoot_.lookup(threadA), *b = threadRoot_.lookup(threadB);
    if (!a || !b || !a->site || !b->site) return false;
    llvm::DenseMap<const Instance *, const Instance *> childOnA;
    for (const Instance *i = a; i->parent; i = i->parent) childOnA[i->parent] = i;
    const Instance *common = nullptr, *childB = nullptr;
    for (const Instance *i = b; i->parent; i = i->parent)
        if (childOnA.count(i->parent)) { common = i->parent; childB = i; break; }
    if (!common) return false;
    const Instance *childA = childOnA.lookup(common);
    auto conditional = [](Operation *holder) { return isa<cir::IfOp, cir::TernaryOp, cir::CaseOp>(holder); };
    // A condition inside a callee on the way down from the common function.
    auto underCondition = [&](const Instance *leaf, const Instance *stop) {
        for (const Instance *i = leaf; i && i != stop && i->parent; i = i->parent) {
            llvm::SmallVector<std::pair<Operation *, unsigned>, 8> path;
            regionPath(cir::CallOp(i->site).getOperation(), i->parent->func, path);
            if (llvm::any_of(path, [&](const auto &h) { return conditional(h.first); })) return true;
        }
        return false;
    };
    llvm::SmallVector<std::pair<Operation *, unsigned>, 8> pa, pb;
    regionPath(cir::CallOp(childA->site).getOperation(), common->func, pa);
    regionPath(cir::CallOp(childB->site).getOperation(), common->func, pb);
    size_t i = 0;
    while (i < pa.size() && i < pb.size() && pa[i] == pb[i]) ++i;
    auto below = [&](const auto &path) {
        for (size_t j = i; j < path.size(); ++j)
            if (conditional(path[j].first)) return true;
        return false;
    };
    if (!(below(pa) || underCondition(a, childA)) || !(below(pb) || underCondition(b, childB))) return false;
    // `if (n) spawn(a); if (n) spawn(b);`: two ifs side by side on one
    // local, same sense, nothing else conditional on either way down, and
    // the local written only before both tests and never published. Then
    // both threads start or neither does, and that is no condition of its
    // own.
    auto sameTest = [&]() {
        if (i >= pa.size() || i >= pb.size()) return false;
        // The if on each path, below statement scopes only.
        auto ifOn = [&](const auto &path) -> std::pair<cir::IfOp, unsigned> {
            size_t j = i;
            while (j < path.size() && isa<cir::ScopeOp>(path[j].first)) ++j;
            if (j >= path.size()) return {};
            for (size_t k = j + 1; k < path.size(); ++k)
                if (conditional(path[k].first)) return {};
            return {dyn_cast<cir::IfOp>(path[j].first), path[j].second};
        };
        auto [ia, ra] = ifOn(pa);
        auto [ib, rb] = ifOn(pb);
        if (!ia || !ib || ia == ib || ra != rb) return false;
        if (underCondition(a, childA) || underCondition(b, childB)) return false;
        // The local itself tested, not a narrowing of it: `(char)n` and
        // `n` differ in truth.
        auto loadOf = [](Value c) {
            if (auto cc = c.getDefiningOp<cir::CastOp>();
                cc && (cc.getKind() == cir::CastKind::int_to_bool || cc.getKind() == cir::CastKind::ptr_to_bool))
                c = cc.getSrc();
            return c.getDefiningOp<cir::LoadOp>();
        };
        cir::LoadOp la = loadOf(ia.getCondition()), lb = loadOf(ib.getCondition());
        if (!la || !lb || la.getAddr() != lb.getAddr()) return false;
        auto slot = la.getAddr().getDefiningOp<cir::AllocaOp>();
        if (!slot || addressEscapes(slot)) return false;
        // Program order, read in the block where the two paths part.
        Block *where = pa[i].first->getBlock();
        auto inBlock = [&](Operation *op) -> Operation * {
            for (Operation *p = op; p; p = p->getParentOp())
                if (p->getBlock() == where) return p;
            return nullptr;
        };
        Operation *ta = inBlock(la), *tb = inBlock(lb);
        if (!ta || !tb || ta == tb) return false;
        Operation *firstTest = ta->isBeforeInBlock(tb) ? ta : tb;
        Operation *secondTest = firstTest == ta ? tb : ta;
        for (Operation *u : slot->getUsers()) {
            if (isa<cir::LoadOp>(u)) continue;
            Operation *w = inBlock(u);
            if (!w || w == firstTest || !w->isBeforeInBlock(firstTest)) return false;
        }
        // And control reaches the second test from the first: nothing from
        // the first up to the second leaves -- a return, break, continue,
        // goto or throw, or a call that does not return, here or in a body
        // it calls -- and the function's flow is what its regions show.
        if (isUnstructured(common->func)) return false;
        llvm::DenseSet<Operation *> seen;
        std::function<bool(Operation *, unsigned)> leaves = [&](Operation *top, unsigned depth) {
            bool out = false;
            top->walk([&](Operation *op) {
                if (out) return WalkResult::interrupt();
                // In a callee, a return ends only the callee, and a break,
                // continue or goto stays inside it. An exception is not
                // followed there: the C++ library's own throws and
                // terminate, on its error paths, are not exits of the
                // program's choosing, and an exception that escapes stops
                // the second start as well.
                if (depth == 0 && isa<cir::ReturnOp, cir::BreakOp, cir::ContinueOp, cir::GotoOp, cir::ThrowOp>(op))
                    out = true;
                if (auto call = dyn_cast<cir::CallOp>(op)) {
                    cir::FuncOp f = call.isIndirect() ? cir::FuncOp() : lookupCallee(call);
                    const bool noReturn = call->hasAttr("noreturn") || (f && f->hasAttr("noreturn"));
                    const StringRef n = f ? f.getSymName() : StringRef();
                    const bool libraryThrow = depth > 0 && (n.starts_with("_ZSt") || n.starts_with("__cxa_"));
                    // An indirect call in the code between the tests may go
                    // anywhere; one in a callee is taken to return, as a
                    // call with no body is.
                    if ((!f && depth == 0) || (noReturn && !libraryThrow)) { out = true; return WalkResult::interrupt(); }
                    if (!f) return WalkResult::advance();
                    // The C++ library and the WTC shim are taken to return
                    // as they say; the program's own bodies are read.
                    const bool library = n.starts_with("_ZNSt") || n.starts_with("_ZNKSt") ||
                                         n.starts_with("_ZSt") || n.starts_with("_ZN3wtc") ||
                                         n.starts_with("_ZNK3wtc");
                    if (!library && !f.getBody().empty() && seen.insert(f).second) {
                        if (depth >= 8) { out = true; return WalkResult::interrupt(); }
                        if (leaves(f, depth + 1)) out = true;
                    }
                }
                return out ? WalkResult::interrupt() : WalkResult::advance();
            });
            return out;
        };
        for (Operation *op = firstTest; op && op != secondTest; op = op->getNextNode())
            if (leaves(op, 0)) return false;
        return true;
    };
    return !sameTest();
}

// Whether a spawn's entry operand is a parameter of the function it sits
// in, through casts and single-assignment slots: then a caller decides the
// entry, and only a walk that knows the caller can resolve it.
//
// Only for a function-pointer operand: std::thread's _M_start_thread takes
// `this` where pthread_create takes the entry, and treating that as an
// entry made every caller of every std::thread constructor reach
// everything.
static bool entryComesFromParameter(Value v) {
    auto ptr = dyn_cast<cir::PointerType>(v.getType());
    if (!ptr || !isa<cir::FuncType>(ptr.getPointee())) return false;
    return isa<BlockArgument>(traceToRoot(v));
}

// std::thread. libstdc++'s constructor `thread(F&&, Args&&...)` is a
// template the translation unit instantiates once per callable type. Its
// body allocates a `_State_impl<_Invoker<tuple<F, Args...>>>`, moves the
// callable into it and hands it to the bodiless `_M_start_thread`. The new
// thread runs the state's virtual `_M_run`, which calls down through
// `_Invoker::operator()` and `std::__invoke_impl` to the callable: a
// lambda's `operator()` by a direct call, a function or a member pointer by
// an indirect call through the tuple. Nothing names `_M_run` but the
// state's vtable, and nothing names the callable but the constructor's
// second operand, so both are read from the constructor.

static bool isStdThreadStart(cir::FuncOp f) {
    return f && f.getSymName().contains("6thread15_M_start_thread");
}

// A template constructor of std::thread, `_ZNSt6threadC[12]I...`; the
// non-template ones (`C2EOS_`, the move constructor) have no `I`.
static bool isStdThreadCtor(cir::FuncOp f) {
    if (!f || f.getBody().empty()) return false;
    StringRef n = f.getSymName();
    return n.consume_front("_ZNSt6threadC") && n.size() > 1 && (n[0] == '1' || n[0] == '2') && n[1] == 'I';
}

// The call in a std::thread constructor that builds the state object, and
// so names its type: `_State_impl<...>::_State_impl(F&&, Args&&...)`.
static cir::CallOp stateConstructorCall(cir::FuncOp threadCtor) {
    cir::CallOp found;
    if (!threadCtor || threadCtor.getBody().empty()) return found;
    threadCtor.walk([&](cir::CallOp call) {
        if (found) return;
        cir::FuncOp callee = lookupCallee(call);
        if (!callee) return;
        StringRef n = callee.getSymName();
        if (!n.starts_with("_ZNSt6thread11_State_impl") || !(n.contains("EC2I") || n.contains("EC1I"))) return;
        if (call.getNumOperands() == 0) return;
        auto pt = dyn_cast<cir::PointerType>(call.getOperand(0).getType());
        if (pt && isa<cir::RecordType>(pt.getPointee())) found = call;
    });
    return found;
}

// The function a member-pointer constant names: `&pool::worker` is a
// private constant record whose first member views the function (a
// virtual member's first member is an offset, not a view).
static cir::FuncOp memberPointerTarget(Value v) {
    auto gg = traceToLocalRoot(v).getDefiningOp<cir::GetGlobalOp>();
    if (!gg) return nullptr;
    auto g = symbolFrom<cir::GlobalOp>(gg, gg.getNameAttr());
    if (!g || !g.getConstant() || !g.getInitialValue()) return nullptr;
    auto rec = dyn_cast<cir::ConstRecordAttr>(*g.getInitialValue());
    if (!rec || rec.getMembers().empty()) return nullptr;
    auto gv = dyn_cast<cir::GlobalViewAttr>(rec.getMembers()[0]);
    if (!gv || (gv.getIndices() && !gv.getIndices().empty())) return nullptr;
    return symbolFrom<cir::FuncOp>(g, gv.getSymbol().getAttr());
}

// The named functions a std::thread constructor's callable operand may be,
// read without a call string: through single-assignment slots, a copy out
// of a member-pointer constant and, for a parameter, every call site of
// the function that holds it. False when some trail ends elsewhere -- at a
// lambda, at a pointer loaded from memory, at a call site that is not
// direct -- and then nothing is claimed about the thread's callable.
static bool callableSources(Value v, unsigned depth, llvm::SmallVectorImpl<cir::FuncOp> &out) {
    if (depth > 8) return false;
    Value t = traceToRoot(v);
    auto add = [&](cir::FuncOp f) {
        if (!llvm::is_contained(out, f)) out.push_back(f);
        return true;
    };
    if (cir::FuncOp f = resolveFunctionOperand(t)) return add(f);
    if (cir::FuncOp f = memberPointerTarget(t)) return add(f);
    // The constructor takes the callable by reference: the operand is the
    // slot that holds a function pointer, or a member-pointer temporary
    // copied out of its constant. Every value the slot takes must be read.
    if (auto slot = t.getDefiningOp<cir::AllocaOp>()) {
        bool any = false;
        for (Operation *u : slot->getUsers()) {
            if (isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) continue;
            Value from;
            if (auto cp = dyn_cast<cir::CopyOp>(u)) {
                if (cp.getDst() != slot.getResult()) return false;
                from = cp.getSrc();
            } else if (auto st = dyn_cast<cir::StoreOp>(u)) {
                if (st.getAddr() != slot.getResult()) return false;
                from = st.getValue();
            } else if (auto call = dyn_cast<cir::CallOp>(u)) {
                // Handed to a std::thread constructor, which reads it.
                if (!isStdThreadCtor(lookupCallee(call))) return false;
                continue;
            } else {
                return false;
            }
            if (!callableSources(from, depth + 1, out)) return false;
            any = true;
        }
        return any;
    }
    auto arg = dyn_cast<BlockArgument>(t);
    if (!arg) return false;
    auto owner = dyn_cast_or_null<cir::FuncOp>(arg.getOwner()->getParentOp());
    if (!owner || owner.getBody().empty() || arg.getOwner() != &owner.getBody().front()) return false;
    auto uses = SymbolTable::getSymbolUses(owner, owner->getParentOfType<ModuleOp>());
    if (!uses) return false;
    bool any = false;
    for (const SymbolTable::SymbolUse &u : *uses) {
        auto site = dyn_cast<cir::CallOp>(u.getUser());
        if (!site || site.isIndirect() || site.getCalleeAttr() != u.getSymbolRef()) return false;
        // A direct call's operands are the callee's parameters, a hidden
        // return slot included on both sides.
        const unsigned k = arg.getArgNumber();
        if (k >= site.getNumOperands() || !callableSources(site.getOperand(k), depth + 1, out)) return false;
        any = true;
    }
    return any;
}

// Computed for the whole module at once, as a fixpoint over the call graph.
// An earlier version recursed and cached "no" for a function while it was
// still being explored, so in a recursive cycle the answer depended on
// where the exploration happened to enter it: one start-up call into a
// recursive group was enough to make a function that does reach the
// predicate answer that it does not, and a pair it touched was reported
// cold.
void ThreadInstanceWalk::setIndirectCalls(CallTargets targets) {
    indirectCalls_ = std::move(targets);
    calledIndirectly_.clear();
    for (auto &[call, fns] : indirectCalls_) calledIndirectly_.insert(fns.begin(), fns.end());
    // What was computed without these edges of the call graph.
    reachesComputed_ = recursiveComputed_ = false;
    reachesCache_.clear();
    recursiveCache_.clear();
}

llvm::DenseSet<Operation *> ThreadInstanceWalk::calledOutOfSight() {
    computeInvokeTargets();
    llvm::DenseSet<Operation *> out;
    for (auto &[call, fns] : indirectCalls_) {
        Operation *in = call->getParentOfType<cir::FuncOp>();
        // In a std::thread's invoker the walk takes the callable the
        // constructor was handed, and no other.
        if (!in || !reachedFuncs_.contains(in) || invokeTargets_.contains(in)) out.insert(fns.begin(), fns.end());
    }
    return out;
}

bool ThreadInstanceWalk::reachesOp(cir::FuncOp f, llvm::function_ref<bool(Operation *)> pred) {
    if (!reachesComputed_) {
        reachesComputed_ = true;
        llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 4>> callers;
        llvm::SmallVector<Operation *, 64> work;
        module_.walk([&](cir::FuncOp fn) {
            if (fn.getBody().empty()) return;
            bool direct = false;
            fn.walk([&](Operation *op) {
                if (pred(op)) { direct = true; return; }
                auto call = dyn_cast<cir::CallOp>(op);
                if (!call) return;
                cir::FuncOp callee = lookupCallee(call);
                if (!callee) return;
                if (getSemanticKind(callee) == SemanticOpKind::ThreadSpawn) {
                    if (isStdThreadStart(callee)) {
                        if (cir::FuncOp entry = stdThreadEntry(call))
                            callers[entry.getOperation()].push_back(fn.getOperation());
                        return;
                    }
                    const unsigned k = spawnEntryOperand(call);
                    if (k >= call.getNumOperands()) return;
                    // Resolved as expand() resolves it, through casts and a
                    // single-assignment slot. With casts alone, a helper
                    // that parks the entry in a local and spawns from it
                    // looked irrelevant and was never expanded, and its
                    // thread -- neither a root, since its address flows only
                    // into a spawn, nor an orphan, since it is internal --
                    // was lost without a word.
                    cir::FuncOp entry = resolveFunctionOperand(call.getOperand(k));
                    if (!entry) entry = resolveFunctionOperand(traceToRoot(call.getOperand(k)));
                    llvm::SmallVector<cir::FuncOp, 4> fromField;
                    if (entry) {
                        callers[entry.getOperation()].push_back(fn.getOperation());
                    } else if (entryFieldFunctions(call.getOperand(k), fromField)) {
                        // Any function stored into the descriptor field the
                        // entry is loaded from (resolveEntries).
                        for (cir::FuncOp e : fromField) callers[e.getOperation()].push_back(fn.getOperation());
                    } else if (entryComesFromParameter(call.getOperand(k))) {
                        // Which thread starts here depends on the caller.
                        // Assume it may reach: the cost is an instance, and
                        // the alternative was never seeing memcached's
                        // worker pool, which create_worker(func, arg) starts.
                        direct = true;
                    }
                    return;
                }
                if (!callee.getBody().empty())
                    callers[callee.getOperation()].push_back(fn.getOperation());
            });
            reachesCache_[fn.getOperation()] = direct;
            if (direct) work.push_back(fn.getOperation());
        });
        for (auto &[call, fns] : indirectCalls_)
            for (Operation *c : fns) callers[c].push_back(call->getParentOfType<cir::FuncOp>());
        // The indirect call in a std::thread's invoker runs the callable
        // the constructor was handed.
        computeInvokeTargets();
        for (auto &[g, targets] : invokeTargets_)
            for (Operation *c : targets.funcs) callers[c].push_back(g);
        while (!work.empty()) {
            Operation *g = work.pop_back_val();
            for (Operation *c : callers.lookup(g)) {
                bool &r = reachesCache_[c];
                if (!r) { r = true; work.push_back(c); }
            }
        }
    }
    return reachesCache_.lookup(f.getOperation());
}

cir::FuncOp ThreadInstanceWalk::stdThreadEntry(cir::CallOp start) {
    if (!isStdThreadStart(lookupCallee(start))) return nullptr;
    auto ctor = start->getParentOfType<cir::FuncOp>();
    if (!isStdThreadCtor(ctor)) return nullptr;
    cir::CallOp sc = stateConstructorCall(ctor);
    if (!sc) return nullptr;
    if (!stateRunComputed_) {
        stateRunComputed_ = true;
        module_.walk([&](cir::FuncOp f) {
            const StringRef n = f.getSymName();
            if (f.getBody().empty() || f.getNumArguments() != 1 || !n.contains("6thread11_State_impl") ||
                !n.ends_with("6_M_runEv"))
                return;
            if (auto pt = dyn_cast<cir::PointerType>(f.getArgument(0).getType()))
                stateRun_[pt.getPointee()] = f.getOperation();
        });
    }
    const Type state = cast<cir::PointerType>(sc.getOperand(0).getType()).getPointee();
    auto run = dyn_cast_or_null<cir::FuncOp>(stateRun_.lookup(state));
    if (run) resolvedRuns_.insert(run.getOperation());
    return run;
}

void ThreadInstanceWalk::computeInvokeTargets() {
    if (invokeTargetsComputed_) return;
    invokeTargetsComputed_ = true;
    module_.walk([&](cir::FuncOp ctor) {
        if (!isStdThreadCtor(ctor)) return;
        cir::CallOp start;
        ctor.walk([&](cir::CallOp c) { if (!start && isStdThreadStart(lookupCallee(c))) start = c; });
        cir::FuncOp entry = start ? stdThreadEntry(start) : cir::FuncOp();
        if (!entry) return;
        // The library's own instantiations under _M_run that hold an
        // indirect call: for a lambda there is none, its operator() is
        // called by name.
        llvm::SmallVector<cir::FuncOp, 4> impls;
        llvm::DenseSet<Operation *> seen;
        llvm::SmallVector<std::pair<cir::FuncOp, unsigned>, 8> work{{entry, 0}};
        while (!work.empty()) {
            auto [f, depth] = work.pop_back_val();
            if (!seen.insert(f.getOperation()).second || depth > 8) continue;
            f.walk([&](cir::CallOp c) {
                cir::FuncOp callee = lookupCallee(c);
                if (!callee) { if (!llvm::is_contained(impls, f)) impls.push_back(f); return; }
                const StringRef n = callee.getSymName();
                if (!callee.getBody().empty() && (n.starts_with("_ZSt") || n.starts_with("_ZNSt")))
                    work.push_back({callee, depth + 1});
            });
        }
        if (impls.empty()) return;
        llvm::SmallVector<cir::FuncOp, 4> cands;
        const bool ok = ctor.getNumArguments() > 1 && callableSources(ctor.getArgument(1), 0, cands);
        for (cir::FuncOp g : impls) {
            InvokeTargets &t = invokeTargets_[g.getOperation()];
            if (!ok) t.unresolved = true;
            for (cir::FuncOp c : cands)
                if (!llvm::is_contained(t.funcs, c.getOperation())) t.funcs.push_back(c.getOperation());
        }
    });
}

cir::FuncOp ThreadInstanceWalk::resolveCallable(Value v, Instance *ctx) const {
    for (unsigned guard = 0; guard < 64; ++guard) {
        Value t = traceToRoot(v);
        if (cir::FuncOp f = resolveFunctionOperand(t)) return f;
        if (cir::FuncOp f = memberPointerTarget(t)) return f;
        if (auto slot = t.getDefiningOp<cir::AllocaOp>()) {
            // The slot the callable is passed by reference from: one value
            // stored or copied into it, read by the constructor.
            Value from;
            for (Operation *u : slot->getUsers()) {
                if (isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) continue;
                Value this_;
                if (auto cp = dyn_cast<cir::CopyOp>(u); cp && cp.getDst() == slot.getResult()) this_ = cp.getSrc();
                else if (auto st = dyn_cast<cir::StoreOp>(u); st && st.getAddr() == slot.getResult()) this_ = st.getValue();
                else if (auto call = dyn_cast<cir::CallOp>(u); call && isStdThreadCtor(lookupCallee(call))) continue;
                else return nullptr;
                if (from) return nullptr;
                from = this_;
            }
            if (!from) return nullptr;
            v = from;
            continue;
        }
        auto arg = dyn_cast<BlockArgument>(t);
        if (!arg || !ctx || !ctx->site || arg.getOwner() != &ctx->func.getBody().front()) return nullptr;
        cir::CallOp site = ctx->site;
        if (getSemanticKind(lookupCallee(site)) == SemanticOpKind::ThreadSpawn) return nullptr;
        const unsigned k = arg.getArgNumber();
        if (k >= site.getNumOperands()) return nullptr;
        v = site.getOperand(k);
        ctx = ctx->parent;
    }
    return nullptr;
}

bool ThreadInstanceWalk::hasIndirectCall(cir::FuncOp f) {
    bool found = false;
    f.walk([&](cir::CallOp call) { if (!lookupCallee(call)) found = true; });
    return found;
}

// A call that may return more than once: setjmp and its kind, vfork.
// Whatever follows it in the function may run again after a longjmp, so the
// function's control flow is not what its regions show.
bool mlir::wtc::returnsTwice(Operation *op) {
    if (isa<cir::EhSetjmpOp>(op)) return true;   // __builtin_setjmp
    auto call = dyn_cast<cir::CallOp>(op);
    if (!call) return false;
    if (call->hasAttr("returns_twice")) return true;
    cir::FuncOp f = lookupCallee(call);
    if (!f) return false;
    if (f->hasAttr("returns_twice")) return true;
    const StringRef n = f.getSymName();
    return n == "setjmp" || n == "_setjmp" || n == "__setjmp" || n == "sigsetjmp" || n == "__sigsetjmp" ||
           n == "savectx" || n == "vfork" || n == "getcontext" || n == "qsetjmp";
}

bool ThreadInstanceWalk::isUnstructured(cir::FuncOp f) const {
    auto it = unstructuredCache_.find(f.getOperation());
    if (it != unstructuredCache_.end()) return it->second;
    bool found = false;
    f.walk([&](Operation *op) {
        if (isa<cir::GotoOp, cir::LabelOp, cir::BrOp, cir::BrCondOp,
                cir::IndirectBrOp, cir::SwitchFlatOp>(op))
            found = true;
        if (returnsTwice(op)) found = true;
    });
    unstructuredCache_[f.getOperation()] = found;
    return found;
}

Mult ThreadInstanceWalk::siteMult(Operation *op, cir::FuncOp f, bool &known) {
    known = true;
    // DPDK's rte_eal_mp_remote_launch starts its function on every worker
    // lcore: one site, many threads.
    if (auto call = dyn_cast<cir::CallOp>(op))
        if (cir::FuncOp callee = lookupCallee(call); callee && callee.getSymName() == "rte_eal_mp_remote_launch")
            return Mult::Many;
    // A loop is a loop whatever else the function does: an operation inside
    // one repeats, goto or no goto.
    for (Operation *p = op->getParentOp(); p && p != f.getOperation(); p = p->getParentOp())
        if (isa<cir::LoopOpInterface>(p)) return Mult::Many;
    if (isUnstructured(f)) { known = false; return Mult::Many; }
    return Mult::One;
}

Mult ThreadInstanceWalk::siteMult(Operation *op, cir::FuncOp f) {
    bool known;
    return siteMult(op, f, known);
}

Count ThreadInstanceWalk::siteCount(Operation *op, cir::FuncOp f) {
    if (auto call = dyn_cast<cir::CallOp>(op))
        if (cir::FuncOp callee = lookupCallee(call); callee && callee.getSymName() == "rte_eal_mp_remote_launch")
            return Count::unbounded();
    if (isUnstructured(f)) return Count::unbounded();
    Count n = Count::one();
    for (Operation *p = op->getParentOp(); p && p != f.getOperation(); p = p->getParentOp()) {
        if (!isa<cir::LoopOpInterface>(p)) continue;
        auto forOp = dyn_cast<cir::ForOp>(p);
        if (!forOp) return Count::unbounded();
        // The step and the condition run once more than the body; a site
        // there is not counted.
        if (!forOp.getBody().isAncestor(op->getParentRegion())) return Count::unbounded();
        n = n * loopTrips(forOp);
        if (n.isUnbounded()) return n;
    }
    return n;
}

// Whether an indirect call could reach a spawn at all: does this module
// take the address of any function that can start a thread?
//
// Treating every indirect call as a possible spawn is sound and useless.
// In memcached's main the phase ended at the first function pointer, long
// before the option parsing and the restart-file parsing that follow, so
// every field written while starting paired against every worker that
// later read it. If no address-taken function can spawn, an indirect call
// cannot either, and the phase survives to where it actually ends.
bool ThreadInstanceWalk::indirectCallCanSpawn() {
    computeSpawns();
    return *indirectSpawns_;
}

// Whether f, or anything it calls, can start a thread.
bool ThreadInstanceWalk::canSpawn(cir::FuncOp f) {
    computeSpawns();
    return spawnsCache_.lookup(f.getOperation());
}

// (record, field) pairs that hold a thread's entry and nothing else reads
// (ThreadInstanceWalk::computeEntryFields): storing a function there hands
// it to a spawn.
using EntryFieldSet = llvm::DenseSet<std::pair<Type, unsigned>>;
static bool flowsOnlyToSpawnEntry(Value v, unsigned depth, Operation *skip = nullptr,
                                  const EntryFieldSet *entryFields = nullptr);

// Whether a use of a function's symbol takes its address, so that the
// function may run somewhere the call graph does not show -- not a direct
// call, and not merely handing it to a spawn as the thread's entry. One
// rule for both askers. The indirect-call check used to count a spawn entry
// as an address taken, so any worker that itself started a thread made
// every indirect call in the module a possible spawn, and main's start-up
// loop before its first function pointer paired against that worker.
static bool takesAddress(const SymbolTable::SymbolUse &use, bool resolvedRun, const EntryFieldSet *entryFields) {
    Operation *user = use.getUser();
    if (auto call = dyn_cast<cir::CallOp>(user))
        return call.getCalleeAttr() != use.getSymbolRef();               // not a direct call
    if (isa<QueuePushOp, QueuePopOp, LockOp, UnlockOp>(user)) return false;   // fallback_impl
    if (auto gg = dyn_cast<cir::GetGlobalOp>(user))
        if (flowsOnlyToSpawnEntry(gg.getResult(), 0, nullptr, entryFields)) return false;
    if (auto g = dyn_cast<cir::GlobalOp>(user)) {
        // A std::thread state's vtable names its _M_run, which runs only as
        // the thread that state starts, and the walk reaches it through the
        // constructor that builds the state -- when some constructor was
        // read as building it. Otherwise the vtable is an address taken,
        // as for any other virtual, and the thread is a root rather than
        // lost.
        if (resolvedRun && g.getSymName().starts_with("_ZTVNSt6thread11_State_impl") &&
            use.getSymbolRef().getRootReference().getValue().ends_with("6_M_runEv"))
            return false;
        // A member-pointer constant, `&pool::worker`, that is only ever
        // copied into a std::thread constructor's callable operand.
        if (g.getConstant() && g.getSymName().starts_with("__const.")) {
            auto uses = SymbolTable::getSymbolUses(g, g->getParentOfType<ModuleOp>());
            if (!uses) return true;
            bool any = false;
            for (const SymbolTable::SymbolUse &u : *uses) {
                auto gg = dyn_cast<cir::GetGlobalOp>(u.getUser());
                if (!gg || !flowsOnlyToSpawnEntry(gg.getResult(), 0)) return true;
                any = true;
            }
            return !any;
        }
    }
    return true;                            // a global initializer, a vtable, anything else
}

bool ThreadInstanceWalk::isAddressTaken(cir::FuncOp f) {
    if (!addressTaken_) {
        addressTaken_.emplace();
        computeInvokeTargets();   // resolves every std::thread entry first
        SymbolTable symbols(module_);
        // The module's body, not the module: asked of an operation that is
        // a symbol table, getSymbolUses reads only that operation's own
        // attributes and finds nothing.
        // An alias names its aliasee, which is no address taken: a call of
        // the alias is a call of the aliasee (lookupCallee). Any other use
        // of the alias takes the aliasee's address -- even one that only
        // reaches a spawn, since a spawn whose entry is the alias, which
        // has no body, starts nothing the walk can follow. A weak alias is
        // none of this: lookupCallee does not follow it, since the link may
        // replace it, and its reference to the aliasee takes the address.
        llvm::SmallVector<std::pair<Operation *, Operation *>, 4> aliases;
        llvm::DenseSet<Operation *> aliasTaken;
        if (auto uses = SymbolTable::getSymbolUses(&module_.getBodyRegion()))
            for (const SymbolTable::SymbolUse &use : *uses)
                if (auto fn = symbols.lookup<cir::FuncOp>(use.getSymbolRef().getRootReference())) {
                    if (auto alias = dyn_cast<cir::FuncOp>(use.getUser());
                        alias && alias.getAliasee() && *alias.getAliasee() == fn.getSymName() &&
                        !cir::isInterposableLinkage(alias.getLinkage())) {
                        aliases.push_back({alias.getOperation(), fn.getOperation()});
                        continue;
                    }
                    if (fn.getAliasee()) {
                        auto call = dyn_cast<cir::CallOp>(use.getUser());
                        if (!call || call.getCalleeAttr() != use.getSymbolRef())
                            aliasTaken.insert(fn.getOperation());
                    }
                    if (!addressTaken_->contains(fn.getOperation()) &&
                        takesAddress(use, resolvedRuns_.contains(fn.getOperation()), &entryFieldSet()))
                        addressTaken_->insert(fn.getOperation());
                }
        for (bool changed = true; changed;) {
            changed = false;
            for (auto [alias, aliasee] : aliases)
                if ((aliasTaken.contains(alias) || addressTaken_->contains(alias)) &&
                    addressTaken_->insert(aliasee).second) {
                    aliasTaken.insert(aliasee);
                    changed = true;
                }
        }
    }
    return addressTaken_->contains(f.getOperation());
}

// Both answers at once, as a fixpoint, for the reason reachesOp gives: a
// recursive cycle must not answer according to where it was entered. The
// indirect-call answer depends on the direct one and feeds back into it, so
// the propagation runs again once it is known.
void ThreadInstanceWalk::computeSpawns() {
    if (indirectSpawns_) return;
    llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 4>> callers;
    llvm::SmallVector<Operation *, 64> work, indirectCallers;
    module_.walk([&](cir::FuncOp fn) {
        if (fn.getBody().empty()) return;
        bool direct = false, indirect = false;
        fn.walk([&](cir::CallOp call) {
            cir::FuncOp callee = lookupCallee(call);
            if (!callee) { indirect = true; return; }
            if (getSemanticKind(callee) == SemanticOpKind::ThreadSpawn) { direct = true; return; }
            if (!callee.getBody().empty())
                callers[callee.getOperation()].push_back(fn.getOperation());
        });
        spawnsCache_[fn.getOperation()] = direct;
        if (direct) work.push_back(fn.getOperation());
        if (indirect) indirectCallers.push_back(fn.getOperation());
    });
    auto propagate = [&] {
        while (!work.empty()) {
            Operation *g = work.pop_back_val();
            for (Operation *c : callers.lookup(g)) {
                bool &r = spawnsCache_[c];
                if (!r) { r = true; work.push_back(c); }
            }
        }
    };
    // The indirect call in a std::thread's invoker runs the callable the
    // constructor was handed, which may itself start threads.
    computeInvokeTargets();
    for (auto &[g, targets] : invokeTargets_)
        for (Operation *c : targets.funcs) callers[c].push_back(g);
    propagate();
    bool any = false;
    module_.walk([&](cir::FuncOp fn) {
        if (!any && !fn.getBody().empty() && spawnsCache_.lookup(fn.getOperation()) &&
            isAddressTaken(fn))
            any = true;
    });
    indirectSpawns_ = any;
    if (any) {
        for (Operation *c : indirectCallers) {
            bool &r = spawnsCache_[c];
            if (!r) { r = true; work.push_back(c); }
        }
        propagate();
    }
}

// The operations of f that no spawn can precede. A pre-order walk is program
// order for structured control flow; once a spawning call is seen, nothing
// after it qualifies. An operation inside a loop whose body can spawn does
// not qualify either, because the second lap follows the first spawn.
const llvm::DenseSet<Operation *> &ThreadInstanceWalk::preSpawnOps(cir::FuncOp f) {
    auto it = preSpawnCache_.find(f.getOperation());
    if (it != preSpawnCache_.end()) return it->second;
    llvm::DenseSet<Operation *> pre;
    // A function with a goto that cannot start a thread, nor call anything
    // that can, runs entirely before any spawn of its own: every operation
    // in it precedes one. Only where a goto and a spawn meet is the order
    // unreadable, and that case is a guess the clients ask about.
    if (isUnstructured(f) && !canSpawn(f) && !(indirectCallCanSpawn() && hasIndirectCall(f))) {
        f.walk([&](Operation *op) { pre.insert(op); });
        return preSpawnCache_[f.getOperation()] = std::move(pre);
    }
    if (!isUnstructured(f)) {
        bool seen = false;
        f.walk<WalkOrder::PreOrder>([&](Operation *op) {
            if (seen) return WalkResult::advance();
            if (auto loop = dyn_cast<cir::LoopOpInterface>(op)) {
                bool loopSpawns = false;
                op->walk([&](cir::CallOp call) {
                    cir::FuncOp callee = lookupCallee(call);
                    if (!callee ? indirectCallCanSpawn()
                                : (getSemanticKind(callee) == SemanticOpKind::ThreadSpawn ||
                                   (!callee.getBody().empty() && canSpawn(callee)))) {
                        loopSpawns = true; return WalkResult::interrupt();
                    }
                    return WalkResult::advance();
                });
                if (loopSpawns) { seen = true; return WalkResult::advance(); }
            }
            if (auto call = dyn_cast<cir::CallOp>(op)) {
                cir::FuncOp callee = lookupCallee(call);
                if (!callee ? indirectCallCanSpawn()
                            : (getSemanticKind(callee) == SemanticOpKind::ThreadSpawn ||
                               (!callee.getBody().empty() && canSpawn(callee)))) {
                    // The call itself is still before the spawn: what the
                    // callee does before its own spawn is start-up too, and
                    // the instance it creates reads that from this set.
                    pre.insert(op);
                    seen = true;
                    return WalkResult::advance();
                }
            }
            pre.insert(op);
            return WalkResult::advance();
        });
    }
    return preSpawnCache_[f.getOperation()] = std::move(pre);
}

bool ThreadInstanceWalk::spawnPrecedes(Operation *op, cir::FuncOp f) {
    return !preSpawnOps(f).count(op);
}

Value ThreadInstanceWalk::singleStoredGlobalValue(cir::GlobalOp g) const {
    if (!globalStoresComputed_) {
        globalStoresComputed_ = true;
        // One pass over every use of every global: the stores through its
        // address, and whether its address goes anywhere but a load.
        llvm::DenseMap<Operation *, llvm::SmallVector<cir::StoreOp, 2>> stores;
        llvm::DenseSet<Operation *> spoiled;
        ModuleOp module = module_;   // a copy of the handle: walk is not const
        // A name used anywhere but in a cir.get_global -- a global_view in
        // another global's initializer, an alias -- is a second way to the
        // storage, and a store through it would not be seen below.
        auto spoilName = [&](Operation *from, StringAttr name) {
            if (auto g = symbolFrom<cir::GlobalOp>(from, name))
                spoiled.insert(g.getOperation());
        };
        if (auto uses = SymbolTable::getSymbolUses(module.getOperation()))
            for (const SymbolTable::SymbolUse &use : *uses) {
                if (isa<cir::GetGlobalOp>(use.getUser())) continue;
                spoilName(use.getUser(), use.getSymbolRef().getRootReference());
            }
        module.walk([&](cir::GlobalOp g) {
            if (auto alias = g.getAliasee()) spoilName(g, StringAttr::get(g.getContext(), *alias));
            if (auto init = g.getInitialValue())
                init->walk([&](SymbolRefAttr ref) { spoilName(g, ref.getRootReference()); });
        });
        module.walk([&](cir::GetGlobalOp gg) {
            auto global = symbolFrom<cir::GlobalOp>(gg, gg.getNameAttr());
            if (!global || !isa<cir::PointerType>(global.getSymType())) return;
            Operation *key = global.getOperation();
            llvm::SmallVector<Value, 4> work{gg.getResult()};
            while (!work.empty()) {
                Value p = work.pop_back_val();
                for (OpOperand &use : p.getUses()) {
                    Operation *u = use.getOwner();
                    if (isa<cir::LoadOp>(u)) continue;
                    if (auto st = dyn_cast<cir::StoreOp>(u)) {
                        if (st.getAddr() == p) stores[key].push_back(st);
                        else spoiled.insert(key);               // the address itself is stored
                        continue;
                    }
                    if (auto c = dyn_cast<cir::CastOp>(u)) {
                        if (c.getKind() == cir::CastKind::bitcast) { work.push_back(c.getResult()); continue; }
                    }
                    spoiled.insert(key);
                }
            }
        });
        for (auto &kv : stores) {
            if (spoiled.count(kv.first)) continue;
            if (kv.second.size() == 1) globalStores_[kv.first] = kv.second[0].getValue();
            globalMultiStores_[kv.first] = kv.second;
        }
    }
    // An initialiser other than null is a second value.
    if (auto init = g.getInitialValue()) {
        auto cp = dyn_cast<cir::ConstPtrAttr>(*init);
        if (!cp || !cp.getValue().getValue().isZero()) return Value();
    }
    return globalStores_.lookup(g.getOperation());
}

static Operation *enclosingLoop(Operation *op, cir::FuncOp f) {
    for (Operation *p = op->getParentOp(); p && p != f.getOperation(); p = p->getParentOp())
        if (isa<cir::LoopOpInterface>(p)) return p;
    return nullptr;
}

bool ThreadInstanceWalk::isInductionOf(Value index, Operation *loop, bool &unitStep) {
    unitStep = false;
    auto forOp = dyn_cast<cir::ForOp>(loop);
    if (!forOp) return false;
    // Through integer conversions to the load of a slot.
    Value v = index;
    for (unsigned guard = 0; guard < 16; ++guard) {
        if (auto c = v.getDefiningOp<cir::CastOp>()) {
            if (c.getKind() != cir::CastKind::integral) return false;
            v = c.getSrc(); continue;
        }
        break;
    }
    auto ld = v.getDefiningOp<cir::LoadOp>();
    if (!ld) return false;
    auto slot = traceToLocalRoot(ld.getAddr()).getDefiningOp<cir::AllocaOp>();
    if (!slot) return false;
    Region &step = forOp.getStep();
    bool stepped = false;
    unitStep = true;
    for (Operation *u : slot->getUsers()) {
        if (isa<cir::LoadOp>(u)) continue;
        auto st = dyn_cast<cir::StoreOp>(u);
        if (!st || st.getValue() == slot.getResult()) return false;
        if (step.isAncestor(u->getParentRegion())) {
            // One step, by one: i++ or i--, or i += 1. Anything else, and
            // the elements the loop hands out are not neighbours.
            if (stepped) unitStep = false;
            stepped = true;
            auto loadsSlot = [&](Value x) {
                auto l = traceToLocalRoot(x).getDefiningOp<cir::LoadOp>();
                return l && traceToLocalRoot(l.getAddr()) == slot.getResult();
            };
            Value nv = st.getValue();
            bool unit = false;
            if (auto inc = nv.getDefiningOp<cir::IncOp>()) unit = loadsSlot(inc.getInput());
            else if (auto dec = nv.getDefiningOp<cir::DecOp>()) unit = loadsSlot(dec.getInput());
            else {
                Value lhs, rhs;
                if (auto add = nv.getDefiningOp<cir::AddOp>()) { lhs = add.getLhs(); rhs = add.getRhs(); }
                else if (auto sub = nv.getDefiningOp<cir::SubOp>()) { lhs = sub.getLhs(); rhs = sub.getRhs(); }
                if (rhs) {
                    auto c = rhs.getDefiningOp<cir::ConstantOp>();
                    auto k = c ? dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
                    unit = k && k.getValue() == 1 && loadsSlot(lhs);
                }
            }
            if (!unit) unitStep = false;
            continue;
        }
        if (loop->isAncestor(u)) return false;        // written in the body or the condition
    }
    if (!stepped) unitStep = false;
    return stepped;
}

// Whether every iteration of the loop reaches `op` once: op sits in the
// loop's body under nothing but scopes -- the body of a cleanup scope
// included, which runs whenever it is reached and only wraps the
// destructors of what it declares; a lambda that captures a std::function
// gets one around the spawn -- and the body has no early exit or jump
// that could skip it on some iterations.
// `exits` admits a return, break or continue elsewhere in the body: the
// operation then runs at most once per iteration, not exactly once.
static bool unconditionalInBody(Operation *op, cir::ForOp loop, bool exits = false) {
    Operation *child = op;
    for (Operation *p = op->getParentOp(); p != loop.getOperation(); child = p, p = p->getParentOp()) {
        if (!p) return false;
        if (isa<cir::ScopeOp>(p)) continue;
        auto cs = dyn_cast<cir::CleanupScopeOp>(p);
        if (!cs || !cs.getBodyRegion().isAncestor(child->getParentRegion())) return false;
    }
    if (!loop.getBody().isAncestor(op->getParentRegion())) return false;
    bool jumps = false;
    loop.getBody().walk([&](Operation *o) {
        if (isa<cir::GotoOp>(o) || (!exits && isa<cir::ContinueOp, cir::BreakOp, cir::ReturnOp>(o))) jumps = true;
    });
    return !jumps;
}

bool ThreadInstanceWalk::canSpawnIn(Operation *op) {
    bool found = false;
    op->walk([&](cir::CallOp call) {
        if (found) return;
        cir::FuncOp callee = lookupCallee(call);
        if (!callee ? indirectCallCanSpawn()
                    : (getSemanticKind(callee) == SemanticOpKind::ThreadSpawn ||
                       (!callee.getBody().empty() && canSpawn(callee))))
            found = true;
    });
    return found;
}

bool ThreadInstanceWalk::canSpawnIn(Region &r) {
    for (Block &b : r)
        for (Operation &op : b)
            if (canSpawnIn(&op)) return true;
    return false;
}

// At most one thread per run of the region: among its operations exactly
// one starts a thread, and that one does so at most once -- a spawn, a
// call to a function that starts at most one per call, a scope or a try
// whose body does, or an `if` both of whose arms do. Anything that can
// repeat (a loop) around it, and anything else that can spawn, makes the
// count possibly more than one. A part that cannot spawn may leave early
// (a return, a break, a continue): that only starts fewer, which is all
// the reading of a counted loop needs -- one thread at most when the loop
// runs at most once. ferret's tpool_create returns from its loop when a
// spawn fails. `std::vector::emplace_back` is the shape this was first
// for: it constructs the thread in place when there is room, else through
// a reallocation that constructs it inside a `try`.
bool ThreadInstanceWalk::spawnsOnce(Region &r, unsigned depth) {
    if (depth > 8 || !r.hasOneBlock()) return false;
    unsigned found = 0;
    for (Operation &op : r.front()) {
        if (auto call = dyn_cast<cir::CallOp>(&op)) {
            cir::FuncOp callee = lookupCallee(call);
            if (!callee) {
                if (indirectCallCanSpawn()) return false;
                continue;
            }
            if (getSemanticKind(callee) == SemanticOpKind::ThreadSpawn) { ++found; continue; }
            if (callee.getBody().empty() || !canSpawn(callee)) continue;
            if (!spawnsOncePerCall(callee, depth + 1)) return false;
            ++found;
            continue;
        }
        if (op.getNumRegions() == 0) continue;
        if (!canSpawnIn(&op)) {
            bool jumps = false;
            op.walk([&](Operation *o) {
                if (isa<cir::GotoOp>(o)) jumps = true;
            });
            if (jumps) return false;
            continue;
        }
        if (auto scope = dyn_cast<cir::ScopeOp>(&op)) {
            if (!spawnsOnce(scope.getScopeRegion(), depth)) return false;
        } else if (auto cs = dyn_cast<cir::CleanupScopeOp>(&op)) {
            if (canSpawnIn(cs.getCleanupRegion()) || !spawnsOnce(cs.getBodyRegion(), depth)) return false;
        } else if (auto tr = dyn_cast<cir::TryOp>(&op)) {
            // A handler that could start a thread would start a second one.
            for (Region &handler : tr.getHandlerRegions())
                if (canSpawnIn(handler)) return false;
            if (!spawnsOnce(tr.getTryRegion(), depth)) return false;
        } else if (auto ifOp = dyn_cast<cir::IfOp>(&op)) {
            if (ifOp.getElseRegion().empty() || !spawnsOnce(ifOp.getThenRegion(), depth) ||
                !spawnsOnce(ifOp.getElseRegion(), depth))
                return false;
        } else {
            return false;   // a loop, a switch, a ternary
        }
        ++found;
    }
    return found == 1;
}

bool ThreadInstanceWalk::spawnsOncePerCall(cir::FuncOp f, unsigned depth) {
    if (!f || f.getBody().empty()) return false;
    if (auto it = spawnsOnceCache_.find(f.getOperation()); it != spawnsOnceCache_.end()) return it->second;
    spawnsOnceCache_[f.getOperation()] = false;   // while in progress: a recursion is never once
    const bool once = !isUnstructured(f) && !isRecursive(f) && spawnsOnce(f.getBody(), depth);
    spawnsOnceCache_[f.getOperation()] = once;
    return once;
}

// At most one thread per iteration, and the iterations counted: the spawn
// sits in the loop's body under nothing but scopes, no other loop encloses
// the loop, the function's control flow is structured, and the instance
// that holds the loop runs once on a thread the module accounts for. The
// loop may be in a caller: then every call on the way down to the spawn
// sits outside any loop of its function, and the loop's body starts at
// most one thread per iteration, through whichever calls it makes -- the
// spawn seen here is then one of the ways it does. An iteration may leave
// early, before or after its spawn: that starts fewer.
Operation *ThreadInstanceWalk::countingLoop(Operation *spawn, const Instance &inst, const Instance **holder) {
    Operation *site = spawn;
    const Instance *cur = &inst;
    *holder = nullptr;
    for (unsigned hops = 0; hops < 8; ++hops) {
        if (cur->threadMult != Mult::One || cur->execUnknown || cur->speculative || cur->recurring ||
            isUnstructured(cur->func))
            return nullptr;
        if (Operation *loop = enclosingLoop(site, cur->func)) {
            auto forOp = dyn_cast<cir::ForOp>(loop);
            if (!forOp || cur->execMult != Mult::One || enclosingLoop(forOp, cur->func) ||
                !unconditionalInBody(site, forOp, /*exits=*/true) || !countedLoop(forOp) ||
                !spawnsOnce(forOp.getBody(), 0))
                return nullptr;
            *holder = cur;
            return forOp.getOperation();
        }
        if (!cur->parent || !cur->site) return nullptr;
        cir::CallOp via = cur->site;
        if (getSemanticKind(lookupCallee(via)) == SemanticOpKind::ThreadSpawn) return nullptr;
        site = via.getOperation();
        cur = cur->parent;
    }
    return nullptr;
}

const DataLayout &ThreadInstanceWalk::dataLayout() const {
    if (!dataLayout_) dataLayout_.emplace(module_);
    return *dataLayout_;
}

Operation *ThreadInstanceWalk::resolveRoot(Value v, Instance *inst, unsigned depth) const {
    return resolveRootImpl(v, inst, depth, cir::CallOp(), nullptr, nullptr);
}

// An element step the walk could not read under a per-thread one: which
// element is not known, so neither is whose it is.
static void settle(Place &place) {
    if (place.unknownIndex) { place.loop = nullptr; place.elem = Type(); place.owner = false; }
}

Place ThreadInstanceWalk::resolvePlace(Value v, Instance *inst) const {
    Place place;
    place.root = resolveRootImpl(v, inst, 0, cir::CallOp(), &place, nullptr);
    if (!place.root) {
        const Unplaced why = place.cause;
        place = Place();
        place.cause = why;
    }
    settle(place);
    return place;
}

llvm::SmallVector<Place, 4> ThreadInstanceWalk::resolvePlaces(Value v, Instance *inst) const {
    llvm::SmallVector<Place, 4> many;
    Place place;
    place.root = resolveRootImpl(v, inst, 0, cir::CallOp(), &place, &many);
    llvm::SmallVector<Place, 4> out;
    if (place.root) {
        out.push_back(place);
    } else if (!many.empty()) {
        out = std::move(many);
    } else {
        Place none;
        none.cause = place.cause == Unplaced::None ? Unplaced::Other : place.cause;
        out.push_back(none);
    }
    for (Place &p : out) settle(p);
    return out;
}

// Adds a place to a set unless an equal one is there: two stores of the
// same handle, one on each arm of an `if`, are one place.
static void addPlace(llvm::SmallVectorImpl<Place> &out, const Place &p) {
    for (const Place &q : out)
        if (q.root == p.root && q.offset == p.offset && q.unknownIndex == p.unknownIndex && q.loop == p.loop)
            return;
    out.push_back(p);
}

static bool isNullPointer(Value v) {
    if (auto c = v.getDefiningOp<cir::ConstantOp>())
        if (auto cp = dyn_cast<cir::ConstPtrAttr>(c.getValue()))
            return cp.getValue().getValue().isZero();
    return false;
}

// A constant that names no object: zeros, integers, floats, null pointers,
// and records and arrays of those. A record written from one -- `c = {0}`,
// `c = { .n = 8 }`, which the front end emits as a copy out of a private
// constant -- holds no address a field listing would want, as a memset
// leaves none. A view of a global, or a pointer of any other value, does.
static bool namesNoObject(Attribute a) {
    if (!a) return true;
    if (isa<cir::ZeroAttr, cir::UndefAttr, cir::PoisonAttr, cir::IntAttr, cir::FPAttr, cir::BoolAttr>(a))
        return true;
    if (auto p = dyn_cast<cir::ConstPtrAttr>(a)) return p.getValue().getValue().isZero();
    if (auto r = dyn_cast<cir::ConstRecordAttr>(a)) {
        for (Attribute m : r.getMembers())
            if (!namesNoObject(m)) return false;
        return true;
    }
    if (auto arr = dyn_cast<cir::ConstArrayAttr>(a)) {
        if (isa<StringAttr>(arr.getElts())) return true;
        auto elts = dyn_cast<ArrayAttr>(arr.getElts());
        if (!elts) return false;
        for (Attribute e : elts)
            if (!namesNoObject(e)) return false;
        return true;
    }
    return false;
}

// Whether what a copy reads from is a constant global that names no object.
static bool copiesNoObject(Value src) {
    auto gg = traceToLocalRoot(src).getDefiningOp<cir::GetGlobalOp>();
    if (!gg) return false;
    auto g = symbolFrom<cir::GlobalOp>(gg, gg.getNameAttr());
    if (!g || !g.getConstant()) return false;
    auto init = g.getInitialValue();
    return !init || namesNoObject(*init);
}

// Whether a store writes a constant record that names no object.
static bool storesNoObject(cir::StoreOp st) {
    auto c = st.getValue().getDefiningOp<cir::ConstantOp>();
    return c && namesNoObject(c.getValue());
}

llvm::ArrayRef<Instance *> ThreadInstanceWalk::instancesOf(cir::FuncOp f) const {
    if (instancesIndexed_ != instances_.size()) {
        instancesByFunc_.clear();
        // Resolved under new instances, a field's candidates may differ.
        fieldCandidates_.clear();
        globalCandidates_.clear();
        slotCandidates_.clear();
        for (const Instance &inst : instances_) {
            cir::FuncOp fn = inst.func;
            instancesByFunc_[fn.getOperation()].push_back(const_cast<Instance *>(&inst));
        }
        instancesIndexed_ = instances_.size();
    }
    auto it = instancesByFunc_.find(f.getOperation());
    if (it == instancesByFunc_.end()) return {};
    return it->second;
}

// Functions with no body that read what they are handed and write nothing
// the walk would want to know of: a memset writes zeros, and a null names
// no object. A copy is not one: it writes whatever pointers it copies.
// Output writes nothing in the program's memory, so it is one here, as it
// is not to the progress check; nor does giving a block back to its heap,
// free or DPDK's rte_free, which ends the block's life and writes no field
// a later load could read.
//
// Exempt by name, so only where the module has no body of its own for the
// name: a body is read instead. And never for an out-parameter, which the
// function writes: posix_memalign's block pointer, pthread_create's thread
// id (writesOutParam).
static bool harmlessCallee(cir::FuncOp f) {
    if (!f) return false;
    // rte_mempool_create runs the program's mp_init and obj_init with the
    // arguments it is handed, which may write through them.
    if ((isAllocator(f) && f.getSymName() != "rte_mempool_create") ||
        getSemanticKind(f) == SemanticOpKind::ThreadSpawn)
        return true;
    const StringRef n = f.getSymName();
    if (n == "memcpy" || n == "memmove") return false;
    // What is deleted has no values any more, as what is freed.
    if (n.starts_with("_ZdlPv") || n.starts_with("_ZdaPv")) return true;
    const AllocKind freed = deallocationKind(f);
    return touchesOnlyItsArguments(f) || freed == AllocKind::Malloc || freed == AllocKind::Rte || n == "puts" ||
           n == "printf" || n == "fprintf";
}

// Whether the function, by its name, writes through its argument `arg`.
static bool writesOutParam(cir::FuncOp f, unsigned arg) {
    if (!f) return false;
    const StringRef n = f.getSymName();
    return arg == 0 && (n == "posix_memalign" || n == "pthread_create");
}

// The functions a call may reach with a body each, for the operand rules
// below: the direct callee, or the resolved targets of an indirect call.
// Empty when the callee is unknown or has no body.
static llvm::SmallVector<cir::FuncOp, 4> calleesWithBodies(cir::CallOp call) {
    llvm::SmallVector<cir::FuncOp, 4> out;
    if (call.isIndirect()) out = indirectCallees(call);
    else if (cir::FuncOp f = lookupCallee(call)) out.push_back(f);
    for (cir::FuncOp f : out)
        if (f.getBody().empty()) return {};
    return out;
}

// The record seen through another type -- `(char *)&c`, `(void *)c` -- is
// written in ways no field listing sees unless every use of the view is a
// load, a memset, a copy out of it, a call to a function known to write
// nothing, a cast back to the record's own type (whose member stores the
// listing sees, and whose other casts the module-wide scan reads), a
// spill into a slot whose address never leaves and whose loads are the
// view again, or an argument to a function with a body whose parameter is
// itself such a view. A store through it, a store of it anywhere else, or
// a call the module cannot see into writes the record whole.
static bool viewWritten(Value p0, Type rec, unsigned depth, llvm::DenseSet<Value> &seen) {
    if (depth > 4) return true;
    auto recordBehind = [&](Type t) -> Type {
        auto pt = dyn_cast<cir::PointerType>(t);
        Type e = pt ? pt.getPointee() : Type();
        while (auto arr = dyn_cast_or_null<cir::ArrayType>(e)) e = arr.getElementType();
        return isa_and_nonnull<cir::RecordType>(e) ? e : Type();
    };
    llvm::SmallVector<Value, 4> work{p0};
    while (!work.empty()) {
        Value p = work.pop_back_val();
        if (!seen.insert(p).second) continue;
        for (OpOperand &use : p.getUses()) {
            Operation *u = use.getOwner();
            if (isa<cir::LoadOp>(u)) continue;
            if (auto cc = dyn_cast<cir::CastOp>(u)) {
                if (cc.getKind() != cir::CastKind::bitcast) return true;
                if (recordBehind(cc.getResult().getType()) != rec) work.push_back(cc.getResult());
                continue;
            }
            if (auto st = dyn_cast<cir::StoreOp>(u)) {
                if (st.getValue() != p) return true;   // a store through the view
                auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
                if (!slot || addressEscapes(slot)) return true;   // the view is published
                for (Operation *su : slot->getUsers())
                    if (auto ld = dyn_cast<cir::LoadOp>(su)) work.push_back(ld.getResult());
                continue;
            }
            if (auto ms = dyn_cast<cir::MemSetOp>(u))
                if (ms.getDst() == p) continue;
            if (auto mc = dyn_cast<cir::MemCpyOp>(u))
                if (mc.getSrc() == p && mc.getDst() != p) continue;
            if (auto mm = dyn_cast<cir::MemMoveOp>(u))
                if (mm.getSrc() == p && mm.getDst() != p) continue;
            if (auto call = dyn_cast<cir::CallOp>(u)) {
                // An out-parameter is written. A thread start is known by
                // what it is (the walk follows its argument to the entry);
                // any other body is read, whatever the name: an allocator or
                // a free of the program's own may write the block.
                const unsigned first = firstRealOperand(call) + (call.isIndirect() ? 1 : 0);
                const unsigned idx = use.getOperandNumber();
                if (idx < first) return true;
                cir::FuncOp callee = call.isIndirect() ? cir::FuncOp() : lookupCallee(call);
                if (writesOutParam(callee, idx - first)) return true;
                if (callee && getSemanticKind(callee) == SemanticOpKind::ThreadSpawn) continue;
                llvm::SmallVector<cir::FuncOp, 4> targets = calleesWithBodies(call);
                if (targets.empty()) {
                    if (harmlessCallee(callee)) continue;
                    return true;
                }
                for (cir::FuncOp f : targets) {
                    if (idx - first >= f.getNumArguments()) return true;
                    if (viewWritten(f.getArgument(idx - first), rec, depth + 1, seen)) return true;
                }
                continue;
            }
            return true;   // anything else
        }
    }
    return false;
}

// Every store into every field of the module, by (record, field), and the
// fields no such list can speak for: the field's address goes somewhere a
// store through it would not be seen (a call, a store of the address, a
// cast to anything but a reinterpretation), or the record it is in -- or a
// record containing that record -- is written as a whole: assigned, copied,
// or handed by pointer to a function with no body in the module.
void ThreadInstanceWalk::computeFieldStores() const {
    fieldStoresComputed_ = true;
    ModuleOp module = module_;
    llvm::DenseSet<Type> whole;   // records written as a whole somewhere
    llvm::DenseSet<Type> rawPointers;   // pointer types copied as bytes into memory of no known type
    auto recordIn = [](Type t) -> Type {
        while (auto arr = dyn_cast_or_null<cir::ArrayType>(t)) t = arr.getElementType();
        return isa_and_nonnull<cir::RecordType>(t) ? t : Type();
    };
    auto recordBehind = [&](Type t) -> Type {
        auto pt = dyn_cast<cir::PointerType>(t);
        return pt ? recordIn(pt.getPointee()) : Type();
    };
    auto fieldKey = [](cir::GetMemberOp gm) -> std::optional<FieldKey> {
        auto pt = dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto rec = pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
        if (!rec || rec.isIncomplete()) return std::nullopt;
        return FieldKey{rec, gm.getIndex()};
    };
    auto harmless = [](cir::FuncOp f) { return harmlessCallee(f); };
    // Whether an operation is in a std::thread's invoker, every callable of
    // which is known and has a body here.
    auto runsKnownCallable = [&](Operation *op) {
        const_cast<ThreadInstanceWalk *>(this)->computeInvokeTargets();
        auto f = op->getParentOfType<cir::FuncOp>();
        auto known = f ? invokeTargets_.find(f.getOperation()) : invokeTargets_.end();
        return known != invokeTargets_.end() && !known->second.unresolved && !known->second.funcs.empty() &&
               llvm::none_of(known->second.funcs,
                             [](Operation *t) { return cast<cir::FuncOp>(t).getBody().empty(); });
    };
    // A constant of type t, written where an object of type t lives: each
    // pointer member it names becomes a value its field takes, in records
    // nested in it and in every element of an array of them. False when the
    // constant's layout is not the type's own (a union, a record emitted
    // as an anonymous one for its padding), which the caller treats as the
    // record written whole.
    std::function<bool(Type, Attribute)> listConstant = [&](Type t, Attribute a) -> bool {
        if (namesNoObject(a)) return true;
        if (auto arrTy = dyn_cast<cir::ArrayType>(t)) {
            auto arr = dyn_cast<cir::ConstArrayAttr>(a);
            auto elts = arr ? dyn_cast<ArrayAttr>(arr.getElts()) : ArrayAttr();
            if (!elts) return false;
            for (Attribute e : elts)
                if (!listConstant(arrTy.getElementType(), e)) return false;
            return true;
        }
        auto rec = dyn_cast<cir::RecordType>(t);
        auto r = dyn_cast<cir::ConstRecordAttr>(a);
        if (!rec || !r || rec.isIncomplete() || rec.isUnion() || r.getType() != t) return false;
        ArrayAttr members = r.getMembers();
        if (members.size() != rec.getMembers().size()) return false;
        for (unsigned i = 0; i < members.size(); ++i) {
            Type mt = rec.getMembers()[i];
            if (isa<cir::PointerType>(mt)) {
                if (!namesNoObject(members[i])) fieldStores_[FieldKey{rec, i}].constants.push_back(members[i]);
                continue;
            }
            if (!listConstant(mt, members[i])) return false;
        }
        return true;
    };
    // The constant a copy reads, when it reads all of a constant global of
    // the type it writes.
    auto constantCopied = [](Value src, Value dst) -> std::optional<std::pair<Type, Attribute>> {
        auto gg = traceToLocalRoot(src).getDefiningOp<cir::GetGlobalOp>();
        if (!gg) return std::nullopt;
        auto g = symbolFrom<cir::GlobalOp>(gg, gg.getNameAttr());
        if (!g || !g.getConstant() || !g.getInitialValue()) return std::nullopt;
        auto dt = dyn_cast<cir::PointerType>(dst.getType());
        if (!dt || dt.getPointee() != g.getSymType()) return std::nullopt;
        return std::make_pair(g.getSymType(), *g.getInitialValue());
    };
    module.walk([&](Operation *op) {
        if (auto gm = dyn_cast<cir::GetMemberOp>(op)) {
            auto key = fieldKey(gm);
            if (!key) return;
            FieldStores &fs = fieldStores_[*key];
            // A union: a store through any member writes every member, so
            // no member's list is complete, and a record member is
            // written whole.
            if (cast<cir::RecordType>(key->first).isUnion()) {
                fs.poisoned = true;
                for (Type m : cast<cir::RecordType>(key->first).getMembers())
                    if (Type rec = recordIn(m)) whole.insert(rec);
                return;
            }
            llvm::SmallVector<Value, 4> work{gm.getResult()};
            while (!work.empty()) {
                Value p = work.pop_back_val();
                for (OpOperand &use : p.getUses()) {
                    Operation *u = use.getOwner();
                    if (isa<cir::LoadOp>(u)) continue;
                    if (auto st = dyn_cast<cir::StoreOp>(u)) {
                        if (st.getAddr() != p) { fs.poisoned = true; continue; }   // the address is published
                        if (isa<cir::RecordType>(st.getValue().getType())) {
                            if (storesNoObject(st)) continue;
                            whole.insert(st.getValue().getType());
                            fs.poisoned = true;
                            continue;
                        }
                        if (isNullPointer(st.getValue())) continue;
                        fs.stores.push_back(st);
                        continue;
                    }
                    if (auto c = dyn_cast<cir::CastOp>(u))
                        if (c.getKind() == cir::CastKind::bitcast) { work.push_back(c.getResult()); continue; }
                    // A part of a record or array field is touched, not the
                    // field: nothing to a pointer-typed field, which has
                    // no parts.
                    if (isa<cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp>(u)) continue;
                    if (auto c = dyn_cast<cir::CastOp>(u))
                        if (c.getKind() == cir::CastKind::array_to_ptrdecay) continue;
                    if (auto ms = dyn_cast<cir::MemSetOp>(u))
                        if (ms.getDst() == p) continue;   // zeros: no object named
                    bool copied = false;
                    Value from;
                    if (auto cp = dyn_cast<cir::CopyOp>(u)) { copied = cp.getDst() == p; from = cp.getSrc(); }
                    if (auto mc = dyn_cast<cir::MemCpyOp>(u)) { copied = mc.getDst() == p; from = mc.getSrc(); }
                    if (auto mm = dyn_cast<cir::MemMoveOp>(u)) { copied = mm.getDst() == p; from = mm.getSrc(); }
                    if (copied && copiesNoObject(from)) continue;   // `= {0}`: no object named
                    if (copied)
                        if (Type rec = recordBehind(p.getType())) whole.insert(rec);
                    fs.poisoned = true;   // a call, a copy, anything else
                }
            }
            return;
        }
        // A record written as a whole, wherever its address came from.
        if (auto st = dyn_cast<cir::StoreOp>(op)) {
            if (isa<cir::RecordType>(st.getValue().getType()) && !storesNoObject(st))
                whole.insert(st.getValue().getType());
            return;
        }
        // A global record with an initialiser that names an object: its
        // fields start with values no store lists, so the initialiser's are
        // listed with them, or the record is given up when they cannot be.
        if (auto g = dyn_cast<cir::GlobalOp>(op)) {
            if (auto init = g.getInitialValue())
                if (!namesNoObject(*init))
                    if (Type rec = recordIn(g.getSymType()))
                        if (!listConstant(g.getSymType(), *init)) whole.insert(rec);
            return;
        }
        // The record seen through another type -- `(char *)&c`, `(void *)
        // c`, `(T *)&c` -- is written in ways no field listing sees: a store
        // through the view, the view stored or handed to code with a body
        // of its own or none at all. Only a load, a memset, a copy out of
        // it and a call to a function known to write nothing leave the
        // listing standing.
        if (auto c = dyn_cast<cir::CastOp>(op)) {
            if (c.getKind() != cir::CastKind::bitcast) return;
            Type rec = recordBehind(c.getSrc().getType());
            if (!rec || recordBehind(c.getResult().getType()) == rec) return;
            // There, too, the object is a void * on its way to its member
            // function.
            if (runsKnownCallable(c)) return;
            llvm::DenseSet<Value> seen;
            if (viewWritten(c.getResult(), rec, 0, seen)) whole.insert(rec);
            return;
        }
        Value dst, src;
        if (auto cp = dyn_cast<cir::CopyOp>(op)) { dst = cp.getDst(); src = cp.getSrc(); }
        else if (auto mc = dyn_cast<cir::MemCpyOp>(op)) { dst = mc.getDst(); src = mc.getSrc(); }
        else if (auto mm = dyn_cast<cir::MemMoveOp>(op)) { dst = mm.getDst(); src = mm.getSrc(); }
        // Bytes copied into memory of no type the module shows -- a pointer
        // or a record into what malloc returned -- become the fields of
        // whatever object the program takes that memory for: every field of
        // the copied pointer's type may hold it, and the copied record any
        // value.
        {
            Value to = dst, from = src;
            if (auto call = dyn_cast<cir::CallOp>(op); call && !call.isIndirect() && call.getNumOperands() == 3)
                if (cir::FuncOp f = lookupCallee(call);
                    f && f.getBody().empty() && (f.getSymName() == "memcpy" || f.getSymName() == "memmove")) {
                    to = call.getOperand(0);
                    from = call.getOperand(1);
                }
            auto toTy = to ? dyn_cast<cir::PointerType>(traceToLocalRoot(to).getType()) : cir::PointerType();
            auto fromTy = from ? dyn_cast<cir::PointerType>(traceToLocalRoot(from).getType()) : cir::PointerType();
            if (toTy && fromTy && isa<cir::VoidType, cir::IntType>(toTy.getPointee())) {
                Type copied = fromTy.getPointee();
                while (auto a = dyn_cast<cir::ArrayType>(copied)) copied = a.getElementType();
                if (isa<cir::PointerType>(copied)) rawPointers.insert(copied);
                else if (isa<cir::RecordType>(copied)) whole.insert(copied);
            }
        }
        if (dst) {
            if (copiesNoObject(src)) return;
            // `pair p{&a, &b}`: the front end copies the record out of a
            // constant, whose members are the values its fields take.
            if (auto c = constantCopied(src, traceToLocalRoot(dst)))
                if (listConstant(c->first, c->second)) return;
            // A record copied whole out of another object of its own type
            // -- `*p = (struct params){.ring = r, ...}`, the compound
            // literal built field by field in a slot of its own -- moves
            // values the field listing already holds: whatever wrote the
            // source's fields is a store into those fields, or is itself
            // seen here and gives the record up. Only an exact copy of an
            // object that really is of the type: memcpy may copy part of
            // one, and a view of another type holds that type's bytes.
            if (auto cp = dyn_cast<cir::CopyOp>(op)) {
                Type rec = recordBehind(dst.getType());
                Value from = traceToLocalRoot(src);
                auto fromTy = dyn_cast<cir::PointerType>(from.getType());
                if (rec && src.getType() == dst.getType() && fromTy && fromTy.getPointee() == rec &&
                    from.getDefiningOp<cir::AllocaOp>())
                    return;
            }
            if (Type rec = recordBehind(traceToLocalRoot(dst).getType())) whole.insert(rec);
            return;
        }
        // A record handed by pointer to code the module cannot see may
        // come back with any of its fields rewritten.
        if (auto call = dyn_cast<cir::CallOp>(op)) {
            if (!calleesWithBodies(call).empty()) return;
            // What a std::thread's invoker calls through a pointer is the
            // callable its constructor was handed, whose body is read like
            // any other.
            if (call.isIndirect() && runsKnownCallable(call)) return;
            cir::FuncOp callee = call.isIndirect() ? cir::FuncOp() : lookupCallee(call);
            const unsigned first = firstRealOperand(call);
            for (auto [i, arg] : llvm::enumerate(call.getOperands())) {
                // Exempt by name, except an out-parameter it writes.
                if (harmless(callee) && !(i >= first && writesOutParam(callee, i - first))) continue;
                if (Type rec = recordBehind(traceToRoot(arg).getType())) whole.insert(rec);
            }
        }
    });
    // A record written as a whole takes every record nested in it along.
    llvm::SmallVector<Type, 8> work(whole.begin(), whole.end());
    while (!work.empty()) {
        auto rec = dyn_cast<cir::RecordType>(work.pop_back_val());
        if (!rec || rec.isIncomplete()) continue;
        for (Type m : rec.getMembers()) {
            while (auto arr = dyn_cast<cir::ArrayType>(m)) m = arr.getElementType();
            if (isa<cir::RecordType>(m) && whole.insert(m).second) work.push_back(m);
        }
    }
    for (auto &kv : fieldStores_)
        if (whole.count(kv.first.first)) kv.second.poisoned = true;
    if (!rawPointers.empty())
        for (auto &kv : fieldStores_)
            if (auto rec = dyn_cast<cir::RecordType>(kv.first.first);
                rec && !rec.isIncomplete() && kv.first.second < rec.getMembers().size() &&
                rawPointers.contains(rec.getMembers()[kv.first.second]))
                kv.second.poisoned = true;
}

bool ThreadInstanceWalk::resolveSources(llvm::ArrayRef<cir::StoreOp> stores, Instance *ctx, bool perInstance,
                                        unsigned depth, llvm::SmallVectorImpl<Place> &out,
                                        Unplaced &why) const {
    for (cir::StoreOp st : stores) {
        llvm::SmallVector<Instance *, 4> contexts;
        if (perInstance) {
            auto f = st->getParentOfType<cir::FuncOp>();
            llvm::ArrayRef<Instance *> insts = f ? instancesOf(f) : llvm::ArrayRef<Instance *>();
            if (insts.size() > kMaxStoreInstances) { why = Unplaced::ManySources; return false; }
            contexts.assign(insts.begin(), insts.end());
            // A store in a function the walk never entered -- an init()
            // that touches no field -- is resolved without a call string.
            if (contexts.empty()) contexts.push_back(nullptr);
        } else {
            contexts.push_back(ctx);
        }
        for (Instance *c : contexts) {
            Place sub;
            llvm::SmallVector<Place, 4> subMany;
            Operation *root = resolveRootImpl(st.getValue(), c, depth + 1, cir::CallOp(), &sub, &subMany);
            // An element the storing thread owns is, to the loading thread,
            // some element: the handle was published, and which thread
            // stored it is not what the loading thread's spawn says.
            auto strip = [&](Place &p) {
                if (perInstance && p.loop) p.unknownIndex = true;
            };
            if (root) {
                sub.root = root;
                strip(sub);
                addPlace(out, sub);
            } else if (!subMany.empty()) {
                for (Place p : subMany) { strip(p); addPlace(out, p); }
            } else {
                // One source nobody can place: the set says nothing, and
                // the reason is that source's, the frontier of what the
                // walk reaches, not the load's.
                if (sub.cause != Unplaced::None) why = sub.cause;
                return false;
            }
            if (out.size() > kMaxSources) { why = Unplaced::ManySources; return false; }
        }
    }
    return !out.empty();
}

bool ThreadInstanceWalk::placeConstant(Attribute a, llvm::SmallVectorImpl<Place> &out) const {
    auto gv = dyn_cast<cir::GlobalViewAttr>(a);
    if (!gv || (gv.getIndices() && !gv.getIndices().empty())) return false;
    auto g = symbolFrom<cir::GlobalOp>(module_, gv.getSymbol().getAttr());
    for (unsigned hop = 0; g && g.getAliasee() && hop < 8; ++hop)
        g = symbolFrom<cir::GlobalOp>(
            module_, StringAttr::get(g.getContext(), *g.getAliasee()));
    if (!g) return false;
    Place p;
    p.root = g.getOperation();
    addPlace(out, p);
    return true;
}

bool ThreadInstanceWalk::placesOfLoad(Value at, Instance *inst, unsigned depth,
                                      llvm::SmallVectorImpl<Place> &out, Unplaced &why) const {
    if (auto slot = at.getDefiningOp<cir::AllocaOp>()) {
        // Every store into the slot, under its own name or a reinterpretation
        // of it, in this very instance; any other use of the address -- a
        // call, a store of the address, a step from it -- is a name for the
        // slot the listing would not see, and ends it. (A review found a
        // store through a bitcast of the slot admitted by the escape check
        // and missing from the list.)
        (void)instancesOf(cir::FuncOp());   // refresh the index, and the memos with it
        const std::pair<Operation *, const Instance *> slotKey{slot.getOperation(), inst};
        if (slotCandidates_[slotKey].inProgress) return false;   // `p = p->next`: set from itself
        if (!slotCandidates_[slotKey].ok && slotCandidates_[slotKey].why == Unplaced::None) {
            slotCandidates_[slotKey].inProgress = true;
            llvm::SmallVector<cir::StoreOp, 4> stores;
            bool listed = true;
            llvm::SmallVector<Value, 4> work{slot.getResult()};
            while (!work.empty() && listed) {
                Value p = work.pop_back_val();
                for (OpOperand &use : p.getUses()) {
                    Operation *u = use.getOwner();
                    if (isa<cir::LoadOp>(u)) continue;
                    if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) continue;
                    if (auto st = dyn_cast<cir::StoreOp>(u)) {
                        if (st.getAddr() != p) { listed = false; break; }
                        if (!isNullPointer(st.getValue())) stores.push_back(st);
                        continue;
                    }
                    if (auto c = dyn_cast<cir::CastOp>(u))
                        if (c.getKind() == cir::CastKind::bitcast) { work.push_back(c.getResult()); continue; }
                    listed = false;
                    break;
                }
            }
            llvm::SmallVector<Value, 4> stored;
            for (cir::StoreOp st : stores) stored.push_back(st.getValue());
            llvm::SmallVector<Place, 4> places;
            Unplaced w = why;
            const bool ok = listed && onlyListed(at, stored) && resolveSources(stores, inst, false, depth, places, w);
            Candidates &m = slotCandidates_[slotKey];
            m.inProgress = false;
            m.ok = ok;
            m.places = std::move(places);
            m.why = ok ? Unplaced::None : w;
        }
        const Candidates &m = slotCandidates_[slotKey];
        if (!m.ok) {
            if (m.why != Unplaced::None) why = m.why;
            return false;
        }
        for (const Place &p : m.places) addPlace(out, p);
        return true;
    }
    llvm::ArrayRef<cir::StoreOp> stores;
    llvm::ArrayRef<Attribute> constants;
    Operation *globalKey = nullptr;
    FieldKey fieldKey;
    if (auto gg = at.getDefiningOp<cir::GetGlobalOp>()) {
        auto g = symbolFrom<cir::GlobalOp>(gg, gg.getNameAttr());
        if (!g) return false;
        singleStoredGlobalValue(g);   // builds the store lists
        if (auto init = g.getInitialValue()) {
            auto cp = dyn_cast<cir::ConstPtrAttr>(*init);
            if (!cp || !cp.getValue().getValue().isZero()) return false;   // a value nobody stored
        }
        auto it = globalMultiStores_.find(g.getOperation());
        if (it == globalMultiStores_.end()) return false;
        stores = it->second;
        globalKey = g.getOperation();
    } else if (auto gm = at.getDefiningOp<cir::GetMemberOp>()) {
        if (!fieldStoresComputed_) computeFieldStores();
        auto pt = dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto rec = pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
        if (!rec || rec.isIncomplete()) return false;
        fieldKey = FieldKey{rec, gm.getIndex()};
        auto it = fieldStores_.find(fieldKey);
        if (it == fieldStores_.end() || it->second.poisoned) return false;
        stores = it->second.stores;
        constants = it->second.constants;
    } else {
        return false;
    }
    llvm::SmallVector<Value, 8> stored;
    for (cir::StoreOp st : stores) stored.push_back(st.getValue());
    if (!onlyListed(at, stored, constants)) return false;
    (void)instancesOf(cir::FuncOp());   // refresh the index, and the memo with it
    // Looked up afresh after the nested resolution: a query inside it may
    // have grown the map.
    auto memo = [&]() -> Candidates & {
        return globalKey ? globalCandidates_[globalKey] : fieldCandidates_[fieldKey];
    };
    if (memo().inProgress) return false;   // a cycle: the field is set from itself
    if (!memo().ok && memo().why == Unplaced::None) {
        memo().inProgress = true;
        llvm::SmallVector<Place, 4> places;
        Unplaced w = why;
        // Null stores name no object; a list of only those is empty.
        llvm::SmallVector<cir::StoreOp, 4> named;
        for (cir::StoreOp st : stores)
            if (!isNullPointer(st.getValue())) named.push_back(st);
        bool ok = true;
        for (Attribute a : constants)
            if (!placeConstant(a, places)) { ok = false; w = Unplaced::Other; break; }
        if (ok && !named.empty()) ok = resolveSources(named, nullptr, true, depth, places, w);
        ok = ok && !places.empty() && places.size() <= kMaxSources;
        Candidates &m = memo();
        m.inProgress = false;
        m.ok = ok;
        m.places = std::move(places);
        m.why = ok ? Unplaced::None : w;
    }
    const Candidates &m = memo();
    if (!m.ok) {
        if (m.why != Unplaced::None) why = m.why;
        return false;
    }
    for (const Place &p : m.places) addPlace(out, p);
    return true;
}

// ---- What a std::thread hands its callable ---------------------------------
//
// std::thread(f, a, b) runs f(a', b'), a' and b' its own copies of the
// arguments ([thread.thread.constr]). Between the two libstdc++ has a tuple
// in an object on the heap, some ten functions deep; the walk reads the rule
// instead: a parameter of the callable that is a pointer is the pointer the
// constructor was handed, one made of a std::reference_wrapper the reference
// in it, and a lambda's captures are those of the lambda it was handed.

static bool isStdFunction(cir::FuncOp f) {
    const StringRef n = f.getSymName();
    return n.starts_with("_ZSt") || n.starts_with("_ZNSt") || n.starts_with("_ZNKSt");
}

// Whether a call only hands on what it is given by reference: std::forward
// and std::move give it back, and the constructor of a std::thread, or of
// one in a vector, reads it.
static bool passesOn(cir::FuncOp f) {
    const StringRef n = f ? f.getSymName() : StringRef();
    return n.starts_with("_ZSt7forwardI") || n.starts_with("_ZSt4moveI");
}
static bool readsForThread(cir::FuncOp f) {
    return isStdThreadCtor(f) || (f && f.getSymName().starts_with("_ZNSt6vectorISt6threadSaIS0_EE12emplace_backI"));
}

// Whether what holds this address only reads through it: here, and in
// every function with a body here that is handed it, as std::make_unique
// hands a constructor the arguments it was given by reference.
static bool onlyRead(Value address, unsigned depth = 0) {
    if (depth > 10) return false;
    for (OpOperand &use : address.getUses()) {
        Operation *u = use.getOwner();
        if (isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) continue;
        if (auto st = dyn_cast<cir::StoreOp>(u)) {
            // Kept in a local reference, it is used where that is.
            auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
            if (st.getAddr() == address || !slot) return false;
            for (Operation *of : slot->getUsers()) {
                if (of == u || isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(of)) continue;
                auto ld = dyn_cast<cir::LoadOp>(of);
                if (!ld || !onlyRead(ld.getResult(), depth + 1)) return false;
            }
            continue;
        }
        if (auto c = dyn_cast<cir::CastOp>(u); c && c.getKind() == cir::CastKind::bitcast) {
            if (!onlyRead(c.getResult(), depth + 1)) return false;
            continue;
        }
        auto call = dyn_cast<cir::CallOp>(u);
        cir::FuncOp to = call ? lookupCallee(call) : cir::FuncOp();
        if (readsForThread(to)) continue;
        if (passesOn(to)) {
            if (!onlyRead(call.getResult(), depth + 1)) return false;
            continue;
        }
        const unsigned i = use.getOperandNumber();
        if (!to || to.getBody().empty() || i >= to.getNumArguments() || !onlyRead(to.getArgument(i), depth + 1))
            return false;
    }
    return true;
}

// The one value a local slot is given, where nothing else writes it, here
// or through its address elsewhere; null if not so.
static Value valueHeld(cir::AllocaOp slot) {
    cir::StoreOp only;
    for (Operation *u : slot->getUsers())
        if (auto st = dyn_cast<cir::StoreOp>(u); st && st.getAddr() == slot.getResult()) {
            if (only) return Value();
            only = st;
        }
    if (!only) return Value();
    // Every use but that store.
    const Value address = slot.getResult();
    for (OpOperand &use : address.getUses()) {
        if (use.getOwner() == only.getOperation()) continue;
        Operation *u = use.getOwner();
        if (isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) continue;
        if (auto c = dyn_cast<cir::CastOp>(u); c && c.getKind() == cir::CastKind::bitcast && onlyRead(c.getResult()))
            continue;
        auto call = dyn_cast<cir::CallOp>(u);
        cir::FuncOp to = call ? lookupCallee(call) : cir::FuncOp();
        if (readsForThread(to)) continue;
        const unsigned i = use.getOperandNumber();
        if (passesOn(to) ? onlyRead(call.getResult())
                         : to && !to.getBody().empty() && i < to.getNumArguments() && onlyRead(to.getArgument(i)))
            continue;
        return Value();
    }
    return only.getValue();
}

// Every step to a member of a record of this type, in the whole module.
llvm::ArrayRef<cir::GetMemberOp> ThreadInstanceWalk::membersOf(Type record) const {
    if (!membersBuilt_) {
        membersBuilt_ = true;
        ModuleOp(module_).walk([&](cir::GetMemberOp g) {
            if (auto pt = dyn_cast<cir::PointerType>(g.getAddr().getType())) members_[pt.getPointee()].push_back(g);
        });
    }
    auto it = members_.find(record);
    return it == members_.end() ? llvm::ArrayRef<cir::GetMemberOp>() : llvm::ArrayRef<cir::GetMemberOp>(it->second);
}

// The argument of the std::thread's constructor that parameter `param` of
// the callable `inst` runs is made from: its address in the function that
// starts the thread, or a function that hands it on, whose instance is put
// in `at`. Null where inst is not what a std::thread runs.
Value ThreadInstanceWalk::threadArgument(Instance *inst, unsigned param, Instance *&at) const {
    if (!inst || !inst->site || !inst->parent || inst->func.getBody().empty()) return Value();
    auto invoker = cir::CallOp(inst->site)->getParentOfType<cir::FuncOp>();
    if (!invoker || !invoker.getSymName().starts_with("_ZSt13__invoke_implI")) return Value();
    // Up through the library to the thread's start, and no other way there.
    Instance *run = inst->parent;
    while (run->parent && run->parent->thread == run->thread) {
        if (!isStdFunction(run->func)) return Value();
        run = run->parent;
    }
    if (!run->site || !run->parent || !isStdThreadStart(lookupCallee(run->site))) return Value();
    Instance *ctor = run->parent;
    if (!isStdThreadCtor(ctor->func) || !ctor->site || !ctor->parent) return Value();
    cir::CallOp made = ctor->site;
    // The constructor's operands: the std::thread, the callable, the rest. A
    // class's call operator has the callable itself for its `this`; a
    // function, or a member function with its object, starts at the rest.
    // Every one is one operand of one parameter, or the count differs (a
    // struct in registers, a result returned through memory) and nothing is
    // said.
    auto callable = dyn_cast<cir::PointerType>(made.getOperand(1).getType());
    const bool object = callable && isa<cir::RecordType>(callable.getPointee()) &&
                        inst->func.getNumArguments() > 0 && inst->func.getArgument(0).getType() == callable;
    const unsigned first = object ? 1 : 2;
    if (inst->func.getNumArguments() + first != made.getNumOperands()) return Value();
    for (unsigned i = 0; i < inst->func.getNumArguments(); ++i)
        if (inst->func.getArgAttr(i, "llvm.sret") || inst->func.getArgAttr(i, "llvm.byval")) return Value();
    // The address handed on by those that build the thread for another.
    Value v = made.getOperand(first + param);
    Instance *ctx = ctor->parent;
    for (unsigned guard = 0; guard < 32; ++guard) {
        Value t = traceToRoot(v);
        if (auto call = t.getDefiningOp<cir::CallOp>(); call && passesOn(lookupCallee(call))) {
            v = call.getOperand(0);
            continue;
        }
        auto arg = dyn_cast<BlockArgument>(t);
        if (!arg) {
            at = ctx;
            return t;
        }
        if (arg.getOwner() != &ctx->func.getBody().front() || !isStdFunction(ctx->func) || !ctx->site ||
            !ctx->parent || getSemanticKind(lookupCallee(ctx->site)) == SemanticOpKind::ThreadSpawn)
            return Value();
        cir::CallOp site = ctx->site;
        if (arg.getArgNumber() >= site.getNumOperands()) return Value();
        v = site.getOperand(arg.getArgNumber());
        ctx = ctx->parent;
    }
    return Value();
}

// The pointer parameter `arg` of what a std::thread runs holds, as a value
// in the instance `at`: null where it is not one of the two forms.
Value ThreadInstanceWalk::threadPointer(BlockArgument arg, Instance *inst, Instance *&at) const {
    Value from = threadArgument(inst, arg.getArgNumber(), at);
    auto slot = from ? from.getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
    if (!slot) return Value();
    // A pointer, of the same type: a base's may lie elsewhere in the object.
    if (slot.getAllocaType() == arg.getType()) return valueHeld(slot);
    auto rec = dyn_cast<cir::RecordType>(slot.getAllocaType());
    if (!rec || !rec.getName() || !rec.getName().getValue().starts_with("std::reference_wrapper<")) return Value();
    // The wrapper std::ref returned, in the slot its register went to.
    auto whole = valueHeld(slot);
    auto ld = whole ? whole.getDefiningOp<cir::LoadOp>() : cir::LoadOp();
    auto reg = ld ? traceToLocalRoot(ld.getAddr()).getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
    Value result = reg ? valueHeld(reg) : Value();
    auto call = result ? traceToLocalRoot(result).getDefiningOp<cir::CallOp>() : cir::CallOp();
    cir::FuncOp ref = call ? lookupCallee(call) : cir::FuncOp();
    if (!ref || call.getNumOperands() != 1 ||
        !(ref.getSymName().starts_with("_ZSt3refI") || ref.getSymName().starts_with("_ZSt4crefI")) ||
        call.getOperand(0).getType() != arg.getType())
        return Value();
    return call.getOperand(0);
}

// What a load from a capture of the lambda a std::thread runs gives: the
// one value stored in that capture where the lambda was made. The thread's
// lambda is a copy, so nothing may store into the capture elsewhere.
Value ThreadInstanceWalk::threadCapture(Value addr, Instance *inst, Instance *&at) const {
    auto gm = addr.getDefiningOp<cir::GetMemberOp>();
    auto self = gm ? dyn_cast<BlockArgument>(traceToRoot(gm.getAddr())) : BlockArgument();
    if (!self || self.getArgNumber() != 0 || !inst || self.getOwner() != &inst->func.getBody().front()) return Value();
    Value from = threadArgument(inst, 0, at);
    auto slot = from ? from.getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
    if (!slot || slot.getResult().getType() != self.getType()) return Value();
    Value held;
    for (cir::GetMemberOp g : membersOf(slot.getAllocaType())) {
        if (g.getIndex() != gm.getIndex()) continue;
        for (Operation *u : g.getResult().getUsers()) {
            if (isa<cir::LoadOp>(u)) continue;
            auto st = dyn_cast<cir::StoreOp>(u);
            if (!st || st.getAddr() != g.getResult() || g.getAddr() != slot.getResult() || held) return Value();
            held = st.getValue();
        }
    }
    // The lambda's own slot: its members stored, then handed on.
    for (Operation *u : slot->getUsers()) {
        if (isa<cir::GetMemberOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) continue;
        auto call = dyn_cast<cir::CallOp>(u);
        cir::FuncOp to = call ? lookupCallee(call) : cir::FuncOp();
        if (!passesOn(to) && !readsForThread(to)) return Value();
    }
    return held;
}

// ---- What a std::unique_ptr points to ---------------------------------------

// The functions that give a unique_ptr of this type another object, or
// take the one it has: with none in the module, it has the one it was made
// with. Told by what may be there, so that one not known here counts.
static bool everReseated(ModuleOp module, Type pointer) {
    bool found = false;
    module.walk([&](cir::FuncOp f) {
        const StringRef n = f.getSymName();
        if (found || !n.starts_with("_ZNSt10unique_ptrI") || f.getNumArguments() == 0 ||
            f.getFunctionType().getInput(0) != pointer)
            return;
        if (n.ends_with("D2Ev") || n.ends_with("D1Ev") || n.ends_with("11get_deleterEv")) return;
        // From a plain pointer.
        const bool ctor = n.contains("EC2I") || n.contains("EC1I");
        auto from = f.getNumArguments() == 2 ? dyn_cast<cir::PointerType>(f.getFunctionType().getInput(1))
                                             : cir::PointerType();
        auto rec = from ? dyn_cast<cir::RecordType>(from.getPointee()) : cir::RecordType();
        const bool other = rec && rec.getName() && rec.getName().getValue().starts_with("std::unique_ptr<");
        if (!ctor || !from || other) found = true;
    });
    return found;
}

// The pointers the constructors of a unique_ptr at `object` are given, by
// every call in the function that makes it: that constructor, or a function
// that returns the unique_ptr, as make_unique does. False where one of them
// cannot be read.
static bool pointersMadeWith(Value object, unsigned depth, llvm::SmallVectorImpl<Value> &pointers) {
    if (depth > 4) return false;
    llvm::SmallVector<Value, 4> names{object};
    while (!names.empty())
        for (OpOperand &use : names.pop_back_val().getUses()) {
            if (auto st = dyn_cast<cir::StoreOp>(use.getOwner())) {
                // Its address in a local slot, as a parameter's is.
                auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
                if (slot && st.getValue() == use.get())
                    for (Operation *u : slot->getUsers())
                        if (auto ld = dyn_cast<cir::LoadOp>(u)) names.push_back(ld.getResult());
                continue;
            }
            auto call = dyn_cast<cir::CallOp>(use.getOwner());
            cir::FuncOp f = call ? lookupCallee(call) : cir::FuncOp();
            if (!f || use.getOperandNumber() != 0) continue;
            const StringRef n = f.getSymName();
            if (n.starts_with("_ZNSt10unique_ptrI") && (n.contains("EC2I") || n.contains("EC1I"))) {
                // One made with no pointer owns nothing until it is given
                // one, which everReseated sees.
                if (call.getNumOperands() == 2) pointers.push_back(call.getOperand(1));
            } else if (f.getArgAttr(0, "llvm.sret")) {
                const size_t before = pointers.size();
                if (f.getBody().empty() || !pointersMadeWith(f.getArgument(0), depth + 1, pointers) ||
                    pointers.size() == before)
                    return false;
            }
        }
    return true;
}

// The one allocation any std::unique_ptr of this type may own, where some
// are given another object after they are made. Whatever moves from one to
// another, each object came to own what it does by a constructor or a
// reset() that was handed a pointer: with the same allocation behind every
// one in the module, there is one object to own. Null where there are
// several, or one cannot be read, or one of another type may be moved in.
cir::CallOp ThreadInstanceWalk::onlyOwned(Type pointer) const {
    auto [known, isNew] = owned_.try_emplace(pointer, cir::CallOp());
    if (!isNew) return known->second;
    cir::CallOp site;
    bool bad = false;
    auto given = [&](Value v) {
        if (isNullPointer(v)) return;
        auto from = traceToRoot(v).getDefiningOp<cir::CallOp>();
        cir::CallOp one = from ? allocationBehind(from) : cir::CallOp();
        if (!one || (site && site != one)) bad = true;
        else site = one;
    };
    ModuleOp(module_).walk([&](cir::CallOp call) {
        cir::FuncOp f = lookupCallee(call);
        if (bad || !f || call.getNumOperands() == 0 || call.getOperand(0).getType() != pointer) return;
        const StringRef n = f.getSymName();
        if (!n.starts_with("_ZNSt10unique_ptrI")) return;
        const bool ctor = n.contains("EC2") || n.contains("EC1"), reset = n.contains("E5resetE");
        if (call.getNumOperands() < 2) return;   // made empty, emptied, asked for its deleter
        const Type with = call.getOperand(1).getType();
        if (with == pointer) return;             // moved, assigned or swapped: of this type
        auto pt = dyn_cast<cir::PointerType>(with);
        auto rec = pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
        const bool other = rec && rec.getName() && rec.getName().getValue().starts_with("std::unique_ptr<");
        if (n.contains("EC2EDn") || n.contains("EC1EDn") || n.contains("aSEDn")) return;   // nullptr
        // The move constructor and the assignment hand reset() what the
        // other released: that is of this type again.
        auto in = call->getParentOfType<cir::FuncOp>();
        if (in && (in.getSymName().starts_with("_ZNSt10unique_ptrI") ||
                   in.getSymName().starts_with("_ZNSt15__uniq_ptr_impl") ||
                   in.getSymName().starts_with("_ZNSt15__uniq_ptr_data")))
            return;
        if (!pt || other || !(ctor || reset)) bad = true;
        else given(call.getOperand(1));
    });
    return owned_[pointer] = bad ? cir::CallOp() : site;
}

// The object `*p`, `p->` or `p.get()` gives, as the allocation the
// unique_ptr was made with; null where p is neither local to a function nor
// a member, or may be given another object, or is made with several.
cir::CallOp ThreadInstanceWalk::uniquePointee(cir::CallOp call, Instance *inst, unsigned depth) const {
    cir::FuncOp f = lookupCallee(call);
    const StringRef n = f ? f.getSymName() : StringRef();
    if (!n.starts_with("_ZNKSt10unique_ptrI") || n.starts_with("_ZNKSt10unique_ptrIA") || call.getNumOperands() != 1 ||
        !(n.ends_with("EdeEv") || n.ends_with("EptEv") || n.ends_with("E3getEv")))
        return nullptr;
    const Type pointer = call.getOperand(0).getType();
    auto [known, isNew] = reseated_.try_emplace(pointer, false);
    if (isNew) known->second = everReseated(module_, pointer);
    if (known->second) return onlyOwned(pointer);
    llvm::SmallVector<Value, 2> made;
    Value at = traceToRoot(call.getOperand(0));
    if (auto gm = at.getDefiningOp<cir::GetMemberOp>()) {
        // A member: that of any object of the class, each made where a
        // constructor makes it. No other object's is told apart from it.
        const Type rec = cast<cir::PointerType>(gm.getAddr().getType()).getPointee();
        for (cir::GetMemberOp g : membersOf(rec))
            if (g.getIndex() == gm.getIndex() && !pointersMadeWith(g.getResult(), 0, made)) return nullptr;
    } else {
        Place place;
        auto slot = dyn_cast_or_null<cir::AllocaOp>(
            resolveRootImpl(call.getOperand(0), inst, depth + 1, cir::CallOp(), &place, nullptr));
        if (!slot || slot.getResult().getType() != pointer || place.offset || place.unknownIndex || place.loop ||
            !pointersMadeWith(slot.getResult(), 0, made) || made.size() != 1)
            return nullptr;
    }
    cir::CallOp site;
    for (Value v : made) {
        auto from = traceToRoot(v).getDefiningOp<cir::CallOp>();
        cir::CallOp one = from ? allocationBehind(from) : cir::CallOp();
        if (!one || (site && site != one)) return nullptr;
        site = one;
    }
    return site;
}

// The one value stored in a capture, in every run of the function that
// makes the lambda. The lambda's class is that expression's alone, so
// whatever object is read, it is one made there or a copy of one.
bool ThreadInstanceWalk::capturedValue(Value addr, Instance *inst,
                                       llvm::SmallVectorImpl<std::pair<Value, Instance *>> &out) const {
    auto gm = addr.getDefiningOp<cir::GetMemberOp>();
    auto self = gm ? dyn_cast<BlockArgument>(traceToRoot(gm.getAddr())) : BlockArgument();
    if (!self || self.getArgNumber() != 0 || !inst || self.getOwner() != &inst->func.getBody().front()) return false;
    // The call operator of a lambda: "...{lambda(int)#1}::operator()", in
    // the mangled form a closure type (Ul), or one ClangIR numbers ($_).
    const StringRef n = inst->func.getSymName();
    if (!(n.contains("clE") && (n.contains("Ul") || n.contains("$_")))) return false;
    const Type rec = cast<cir::PointerType>(self.getType()).getPointee();
    cir::StoreOp only;
    for (cir::GetMemberOp g : membersOf(rec)) {
        if (g.getIndex() != gm.getIndex()) continue;
        for (Operation *u : g.getResult().getUsers()) {
            if (isa<cir::LoadOp>(u)) continue;
            auto st = dyn_cast<cir::StoreOp>(u);
            // In a copy or move of the lambda the value is another's.
            if (st && st.getAddr() == g.getResult())
                if (auto ld = traceToRoot(st.getValue()).getDefiningOp<cir::LoadOp>())
                    if (auto from = traceToLocalRoot(ld.getAddr()).getDefiningOp<cir::GetMemberOp>();
                        from && from.getIndex() == g.getIndex() && from.getAddr().getType() == g.getAddr().getType())
                        continue;
            if (!st || st.getAddr() != g.getResult() || only) return false;
            only = st;
        }
    }
    // Made in a local slot, member by member, and nowhere else.
    auto made = only ? only.getAddr().getDefiningOp<cir::GetMemberOp>().getAddr().getDefiningOp<cir::AllocaOp>()
                     : cir::AllocaOp();
    if (!made) return false;
    llvm::ArrayRef<Instance *> runs = instancesOf(only->getParentOfType<cir::FuncOp>());
    if (runs.size() > kMaxStoreInstances) return false;
    if (runs.empty()) out.push_back({only.getValue(), nullptr});
    for (Instance *i : runs) out.push_back({only.getValue(), i});
    return true;
}

// What a parameter is where no call string says: the operand of every call
// of its function, each read in every run of the function it is in, or by
// the same rule where the walk entered none (a constructor that only keeps
// a pointer reaches no queue, and is not entered). False where a call may
// not be seen, where the function hands its own parameter back to itself,
// and once the module's share of this work is done: the paths through a
// chain of such functions multiply.
bool ThreadInstanceWalk::everyArgument(
    BlockArgument arg, llvm::function_ref<bool(Value, Instance *)> each) const {
    auto f = dyn_cast<cir::FuncOp>(arg.getOwner()->getParentOp());
    if (!f || arg.getOwner() != &f.getBody().front()) return false;
    if (!sitesBuilt_) {
        sitesBuilt_ = true;
        ModuleOp(module_).walk([&](Operation *op) {
            if (auto call = dyn_cast<cir::CallOp>(op))
                if (cir::FuncOp g = lookupCallee(call)) sites_[g].push_back(call);
        });
    }
    if (const_cast<ThreadInstanceWalk *>(this)->isAddressTaken(f) || (callableElsewhere_ && callableElsewhere_(f)))
        return false;
    auto it = sites_.find(f);
    if (it == sites_.end() || it->second.size() > kMaxStoreInstances) return false;
    if (!argumentsOpen_.insert(arg).second) return false;
    llvm::scope_exit close([&] { argumentsOpen_.erase(arg); });
    for (cir::CallOp call : it->second) {
        if (arg.getArgNumber() >= call.getNumOperands()) return false;
        llvm::ArrayRef<Instance *> runs = instancesOf(call->getParentOfType<cir::FuncOp>());
        if (runs.size() > kMaxStoreInstances) return false;
        // Copied: what is asked of each may grow the index.
        llvm::SmallVector<Instance *, 4> in(runs.begin(), runs.end());
        if (in.empty()) in.push_back(nullptr);
        for (Instance *i : in)
            if (++argumentsRead_ > kMaxArgumentsRead || !each(call.getOperand(arg.getArgNumber()), i)) return false;
    }
    return true;
}

// The values a load through `at` may give where that is a reference handed
// down: the one value of the local slot it names, wherever that is.
bool ThreadInstanceWalk::throughReference(Value at, Instance *inst, unsigned depth,
                                          llvm::SmallVectorImpl<std::pair<Value, Instance *>> &out) const {
    if (depth > 16) return false;
    Value t = traceToRoot(at);
    if (auto call = t.getDefiningOp<cir::CallOp>())
        return passesOn(lookupCallee(call)) && throughReference(call.getOperand(0), inst, depth + 1, out);
    if (auto slot = t.getDefiningOp<cir::AllocaOp>()) {
        Value held = valueHeld(slot);
        if (held) out.push_back({held, inst});
        return static_cast<bool>(held);
    }
    auto arg = dyn_cast<BlockArgument>(t);
    if (!arg) return false;
    if (!inst)
        return everyArgument(arg, [&](Value v, Instance *i) { return throughReference(v, i, depth + 1, out); });
    if (!inst->site || arg.getOwner() != &inst->func.getBody().front() ||
        getSemanticKind(lookupCallee(inst->site)) == SemanticOpKind::ThreadSpawn)
        return false;
    cir::CallOp site = inst->site;
    return arg.getArgNumber() < site.getNumOperands() &&
           throughReference(site.getOperand(arg.getArgNumber()), inst->parent, depth + 1, out);
}

// The place every one of these values names, or, where several may be, all
// of them in `many`, with the steps taken so far.
Operation *ThreadInstanceWalk::resolveEach(llvm::ArrayRef<std::pair<Value, Instance *>> values, unsigned depth,
                                           Place *place, llvm::SmallVectorImpl<Place> *many) const {
    llvm::SmallVector<Place, 4> places;
    for (auto [v, in] : values) {
        Place sub;
        llvm::SmallVector<Place, 4> several;
        if (Operation *root = resolveRootImpl(v, in, depth + 1, cir::CallOp(), &sub, &several)) {
            sub.root = root;
            addPlace(places, sub);
        } else if (!several.empty()) {
            for (const Place &p : several) addPlace(places, p);
        } else {
            return nullptr;
        }
        if (places.size() > kMaxSources) return nullptr;
    }
    if (places.empty() || !place) return nullptr;
    for (Place &p : places) {
        p.offset += place->offset;
        p.handed |= place->handed;
        if (place->unknownIndex || place->loop || p.loop) p.unknownIndex = true;
        p.owner = false;
    }
    if (places.size() == 1 && !places.front().oneOf) {
        *place = places.front();
        return place->root;
    }
    if (!many) return nullptr;
    for (Place &p : places) p.oneOf = true;
    many->append(places.begin(), places.end());
    return nullptr;
}

Operation *ThreadInstanceWalk::resolveRootImpl(Value v, Instance *inst, unsigned depth, cir::CallOp via,
                                               Place *place, llvm::SmallVectorImpl<Place> *many) const {
    auto fail = [&](Unplaced why) -> Operation * {
        if (place && place->cause == Unplaced::None) place->cause = why;
        return nullptr;
    };
    if (depth > 64) return fail(Unplaced::Other);
    Value t = traceToRoot(v);
    // A member's address handed on -- `&r->prod` as the argument of the
    // routine that moves a queue's head -- is so many bytes into the record
    // it is a member of; a union's members all start where the union does.
    if (auto gm = t.getDefiningOp<cir::GetMemberOp>()) {
        if (!place) return fail(Unplaced::Other);
        auto ptrTy = dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto rec = ptrTy ? dyn_cast<cir::RecordType>(ptrTy.getPointee()) : cir::RecordType();
        if (!rec || rec.isIncomplete()) return fail(Unplaced::Other);
        place->offset += rec.getElementOffset(dataLayout(), gm.getIndex());
        return resolveRootImpl(gm.getAddr(), inst, depth + 1, via, place, many);
    }
    // An element step. A constant index is so many bytes in; the
    // induction variable of the loop that spawned this thread, at the
    // spawn, means each thread the spawn starts gets its own element;
    // anything else is some element of the array.
    Value stepIndex, stepBase;
    Type stepElem;
    if (auto ps = t.getDefiningOp<cir::PtrStrideOp>()) {
        stepIndex = ps.getStride(); stepBase = ps.getBase();
        stepElem = cast<cir::PointerType>(ps.getBase().getType()).getPointee();
    } else if (auto ge = t.getDefiningOp<cir::GetElementOp>()) {
        stepIndex = ge.getIndex(); stepBase = ge.getBase();
        if (auto arr = dyn_cast<cir::ArrayType>(cast<cir::PointerType>(ge.getBase().getType()).getPointee()))
            stepElem = arr.getElementType();
    }
    if (stepBase) {
        if (!place || !stepElem || isa<cir::VoidType, cir::FuncType>(stepElem)) return fail(Unplaced::Other);
        const uint64_t elemSize = dataLayout().getTypeSize(stepElem);
        auto c = traceToLocalRoot(stepIndex).getDefiningOp<cir::ConstantOp>();
        auto k = c ? dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
        if (k && !k.getValue().isNegative() && k.getValue().getActiveBits() <= 32) {
            place->offset += k.getValue().getZExtValue() * elemSize;
            return resolveRootImpl(stepBase, inst, depth + 1, via, place, many);
        }
        Operation *loop = via ? enclosingLoop(via.getOperation(), inst->func) : nullptr;
        bool unitStep = false;
        if (loop && loop->isAncestor(t.getDefiningOp()) && isInductionOf(stepIndex, loop, unitStep)) {
            place->loop = loop;
            place->elem = stepElem;
            // Neighbouring elements both have a thread only when the loop
            // walks the array one element at a time, spawns on every
            // iteration, and is the only repetition around the spawn.
            auto forOp = dyn_cast<cir::ForOp>(loop);
            place->owner = unitStep && forOp && unconditionalInBody(via.getOperation(), forOp) &&
                           !enclosingLoop(loop, inst->func) && inst->execMult == Mult::One &&
                           !inst->execUnknown && inst->threadMult == Mult::One && !inst->recurring;
            return resolveRootImpl(stepBase, inst, depth + 1, cir::CallOp(), place, many);
        }
        place->unknownIndex = true;
        return resolveRootImpl(stepBase, inst, depth + 1, cir::CallOp(), place, many);
    }
    // The object an allocator returned: the allocator call is its identity,
    // behind any wrapper that hands it back -- the same object may also
    // leave the wrapper by a global it stores, and two names for it must be
    // one root. How many times it is made is read from the call graph
    // (siteRunsOnce), not from the wrapper's own loop structure alone.
    // A wrapper that hands back one of several allocations, as a
    // constructor choosing between allocators does, hands back one of
    // several objects: the steps taken so far apply to each, and none is
    // owned.
    auto oneOfSites = [&](llvm::ArrayRef<cir::CallOp> sites) -> Operation * {
        if (sites.size() == 1) { cir::CallOp s = sites.front(); return s.getOperation(); }
        if (sites.empty() || !many || !place) return fail(Unplaced::CallResult);
        if (sites.size() > kMaxSources) return fail(Unplaced::ManySources);
        for (cir::CallOp s : sites) {
            Place p = *place;
            p.root = s.getOperation();
            p.owner = false;
            p.oneOf = true;
            many->push_back(p);
        }
        return nullptr;
    };
    if (auto call = t.getDefiningOp<cir::CallOp>()) {
        if (cir::CallOp made = uniquePointee(call, inst, depth)) call = made;
        return oneOfSites(allocationsBehind(call));
    }
    // A pointer loaded from a global the module writes exactly once: the
    // loaded value is the one stored, wherever the load is. The stored
    // value is resolved without an instance, since the storing function's
    // instance is not this one: a global, an allocation, nothing else.
    if (auto ld = t.getDefiningOp<cir::LoadOp>()) {
        Value at = traceToLocalRoot(ld.getAddr());
        Instance *maker = nullptr;
        if (Value held = threadCapture(at, inst, maker)) {
            if (place) place->handed = true;
            return resolveRootImpl(held, maker, depth + 1, cir::CallOp(), place, many);
        }
        // A capture of a lambda called some other way, by a std::function
        // say: what was stored in it, wherever the lambda was made.
        {
            llvm::SmallVector<std::pair<Value, Instance *>, 4> values;
            if (capturedValue(at, inst, values)) {
                const size_t before = many ? many->size() : 0;
                if (place) place->handed = true;
                if (Operation *root = resolveEach(values, depth, place, many)) return root;
                if (many && many->size() > before) return nullptr;
            }
        }
        // Read through a reference that was handed down.
        if (isa<BlockArgument>(at) || (at.getDefiningOp<cir::CallOp>() && !isa<cir::LoadOp>(at.getDefiningOp()))) {
            llvm::SmallVector<std::pair<Value, Instance *>, 4> values;
            if (throughReference(at, inst, 0, values)) {
                const size_t before = many ? many->size() : 0;
                if (Operation *root = resolveEach(values, depth, place, many)) return root;
                if (many && many->size() > before) return nullptr;
            }
        }
        Unplaced why = Unplaced::Other;
        if (auto gg = at.getDefiningOp<cir::GetGlobalOp>()) {
            why = Unplaced::LoadedGlobal;
            auto g = symbolFrom<cir::GlobalOp>(gg, gg.getNameAttr());
            Value stored = g ? singleStoredGlobalValue(g) : Value();
            if (stored && !onlyListed(at, stored)) return fail(why);
            if (stored) {
                Value s = traceToRoot(stored);
                if (auto call = s.getDefiningOp<cir::CallOp>()) {
                    llvm::SmallVector<cir::CallOp, 4> sites = allocationsBehind(call);
                    if (!sites.empty()) return oneOfSites(sites);
                    if (!many) return fail(Unplaced::CallResult);
                } else if (auto sg = s.getDefiningOp<cir::GetGlobalOp>()) {
                    return symbolFrom<cir::GlobalOp>(sg, sg.getNameAttr()).getOperation();
                } else if (!many) {
                    return fail(Unplaced::Other);
                }
            }
        } else if (at.getDefiningOp<cir::GetMemberOp>()) {
            why = Unplaced::LoadedField;
        } else if (at.getDefiningOp<cir::AllocaOp>()) {
            why = Unplaced::LoadedSlot;
        }
        if (!many || !place || why == Unplaced::Other) return fail(why);
        // Written in several places, each of which the walk can place: the
        // handle is one of those places. The steps taken so far -- a
        // constant index, an element the thread owns -- apply to each.
        llvm::SmallVector<Place, 4> places;
        if (!placesOfLoad(at, inst, depth, places, why)) return fail(why);
        for (Place &p : places) {
            p.offset += place->offset;
            p.handed |= place->handed;
            if (place->unknownIndex) p.unknownIndex = true;
            if (place->loop) {
                if (p.loop && p.loop != place->loop) p.unknownIndex = true;
                else { p.loop = place->loop; p.elem = place->elem; }
            }
            p.owner = false;
            p.oneOf = true;
        }
        if (places.size() == 1) {
            // One place under every store: not one of, but that one.
            *place = places.front();
            place->oneOf = false;
            return place->root;
        }
        many->append(places.begin(), places.end());
        return nullptr;
    }
    if (auto gg = t.getDefiningOp<cir::GetGlobalOp>()) {
        auto g = symbolFrom<cir::GlobalOp>(gg, gg.getNameAttr());
        // An alias has no storage of its own: the object is the aliasee's,
        // and two names for one storage must be one root, or a pair split
        // across the two names is missed.
        for (unsigned hop = 0; g && g.getAliasee() && hop < 8; ++hop)
            g = symbolFrom<cir::GlobalOp>(
                g, StringAttr::get(g.getContext(), *g.getAliasee()));
        return g ? g.getOperation() : fail(Unplaced::Other);
    }
    if (auto alloca = t.getDefiningOp<cir::AllocaOp>())
        return alloca.getOperation();
    auto arg = dyn_cast<BlockArgument>(t);
    if (!arg) {
        if (auto c = t.getDefiningOp<cir::CastOp>())
            if (c.getKind() == cir::CastKind::int_to_ptr) return fail(Unplaced::Integer);
        return fail(Unplaced::Other);
    }
    if (!inst) {
        // No call string: every call of the function there is.
        llvm::SmallVector<std::pair<Value, Instance *>, 4> values;
        if (everyArgument(arg, [&](Value w, Instance *i) { values.push_back({w, i}); return values.size() <= 64; })) {
            const size_t before = many ? many->size() : 0;
            if (Operation *root = resolveEach(values, depth, place, many)) return root;
            if (many && many->size() > before) return nullptr;
        }
        return fail(Unplaced::RootParameter);
    }
    if (!inst->site) return fail(Unplaced::RootParameter);   // a root: nobody passed it
    if (arg.getOwner() != &inst->func.getBody().front()) return fail(Unplaced::Other);
    const unsigned i = arg.getArgNumber();
    Instance *maker = nullptr;
    if (Value handed = threadPointer(arg, inst, maker)) {
        if (place) place->handed = true;
        return resolveRootImpl(handed, maker, depth + 1, cir::CallOp(), place, many);
    }
    cir::CallOp site = inst->site;
    unsigned idx;
    if (getSemanticKind(lookupCallee(site)) == SemanticOpKind::ThreadSpawn) {
        // A std::thread's _M_run has one parameter, the state object the
        // constructor allocated; the spawn's own operands say nothing.
        if (isStdThreadStart(lookupCallee(site))) {
            cir::CallOp sc = i == 0 ? stateConstructorCall(site->getParentOfType<cir::FuncOp>()) : cir::CallOp();
            if (!sc) return fail(Unplaced::Other);
            return resolveRootImpl(sc.getOperand(0), inst->parent, depth + 1, cir::CallOp(), place, many);
        }
        // The entry's parameter i is the i-th argument the spawn passes on.
        idx = spawnFirstArgOperand(site) + i;
    } else {
        idx = i;
    }
    if (idx >= site.getNumOperands()) return fail(Unplaced::Other);
    // Only a spawn hands each thread its own element; through a plain call
    // the per-thread reading does not apply.
    const bool spawn = getSemanticKind(lookupCallee(site)) == SemanticOpKind::ThreadSpawn;
    return resolveRootImpl(site.getOperand(idx), inst->parent, depth + 1,
                           spawn ? site : cir::CallOp(), place, many);
}

Mult ThreadInstanceWalk::multWithinThread(const Instance &inst, bool &known) {
    known = true;
    Mult m = Mult::One;
    for (const Instance *p = &inst; p; p = p->parent) {
        if (p->recurring) m = Mult::Many;
        if (!p->site || !p->parent) break;
        if (getSemanticKind(lookupCallee(p->site)) == SemanticOpKind::ThreadSpawn) break;   // the thread's entry
        bool k;
        cir::CallOp at = p->site;
        const Mult site = siteMult(at.getOperation(), p->parent->func, k);
        if (!k) known = false;
        m = join(m, site);
    }
    return m;
}

bool ThreadInstanceWalk::siteRunsOnce(Operation *op, unsigned depth) {
    auto f = op->getParentOfType<cir::FuncOp>();
    if (!f || depth > 16) return false;
    bool known;
    if (siteMult(op, f, known) != Mult::One || !known) return false;
    if (runsOnce(f)) return true;
    if (f.getSymName() == "main") return true;
    if (instanceCount(f) > 0) return false;     // the walk saw it run more than once
    if (isAddressTaken(f)) return false;
    if (!callersComputed_) {
        callersComputed_ = true;
        ModuleOp module = module_;
        module.walk([&](cir::CallOp call) {
            if (cir::FuncOp callee = lookupCallee(call))
                callers_[callee.getOperation()].push_back(call.getOperation());
        });
    }
    auto it = callers_.find(f.getOperation());
    if (it == callers_.end() || it->second.size() != 1) return false;
    return siteRunsOnce(it->second.front(), depth + 1);
}

cir::FuncOp ThreadInstanceWalk::resolveEntry(Value v, Instance *inst, unsigned depth) const {
    if (depth > 64 || !inst) return nullptr;
    if (cir::FuncOp f = resolveFunctionOperand(v)) return f;
    Value t = traceToRoot(v);
    if (cir::FuncOp f = resolveFunctionOperand(t)) return f;
    auto arg = dyn_cast<BlockArgument>(t);
    if (!arg || !inst->site) return nullptr;
    if (arg.getOwner() != &inst->func.getBody().front()) return nullptr;
    cir::CallOp site = inst->site;
    unsigned idx = arg.getArgNumber();
    if (getSemanticKind(lookupCallee(site)) == SemanticOpKind::ThreadSpawn)
        idx += spawnFirstArgOperand(site);
    if (idx >= site.getNumOperands()) return nullptr;
    return resolveEntry(site.getOperand(idx), inst->parent, depth + 1);
}

void ThreadInstanceWalk::computeEntryFields() const {
    entryFields_.emplace();
    entryFieldKeys_.clear();
    ModuleOp module = module_;
    auto recordAt = [](Value p) -> cir::RecordType {
        auto pt = dyn_cast<cir::PointerType>(p.getType());
        return pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
    };
    // The candidates: a member of function pointer type some get_member
    // names, in a record that is not a union.
    llvm::DenseMap<std::pair<Type, unsigned>, EntryField> cands;
    llvm::DenseSet<Type> records;
    module.walk([&](cir::GetMemberOp gm) {
        cir::RecordType rec = recordAt(gm.getAddr());
        if (!rec || rec.isIncomplete() || rec.isUnion() || gm.getIndex() >= rec.getMembers().size()) return;
        auto pt = dyn_cast<cir::PointerType>(rec.getMembers()[gm.getIndex()]);
        if (!pt || !isa<cir::FuncType>(pt.getPointee())) return;
        cands.try_emplace({rec, gm.getIndex()});
        records.insert(rec);
    });
    if (cands.empty()) return;
    // Whether t is one of the records, or a chain of pointers and arrays
    // to one; and whether it holds one by value (itself, or an array).
    auto mentioned = [&](Type t) -> Type {
        for (unsigned i = 0; i < 16 && t; ++i) {
            if (records.contains(t)) return t;
            if (auto p = dyn_cast<cir::PointerType>(t)) t = p.getPointee();
            else if (auto a = dyn_cast<cir::ArrayType>(t)) t = a.getElementType();
            else return Type();
        }
        return Type();
    };
    auto held = [&](Type t) -> Type {
        while (auto a = dyn_cast_or_null<cir::ArrayType>(t)) t = a.getElementType();
        return t && records.contains(t) ? t : Type();
    };
    auto pointerTo = [&](Type t) -> Type {
        auto p = dyn_cast<cir::PointerType>(t);
        return p && records.contains(p.getPointee()) ? p.getPointee() : Type();
    };
    llvm::DenseSet<Type> rejected;
    // Held by value in another record, or in a global: the object is then
    // reached, copied or initialised as part of something else.
    llvm::DenseSet<Type> seenTypes;
    std::function<void(Type)> visitType = [&](Type t) {
        if (!t || !seenTypes.insert(t).second) return;
        if (auto p = dyn_cast<cir::PointerType>(t)) return visitType(p.getPointee());
        if (auto a = dyn_cast<cir::ArrayType>(t)) return visitType(a.getElementType());
        auto rec = dyn_cast<cir::RecordType>(t);
        if (!rec || rec.isIncomplete()) return;
        for (Type m : rec.getMembers()) {
            if (Type r = held(m)) rejected.insert(r);
            visitType(m);
        }
    };
    module.walk([&](Operation *op) {
        for (Type t : op->getResultTypes()) visitType(t);
        if (auto g = dyn_cast<cir::GlobalOp>(op)) {
            visitType(g.getSymType());
            if (Type r = held(g.getSymType())) rejected.insert(r);
        }
        if (auto a = dyn_cast<cir::AllocaOp>(op)) visitType(a.getAllocaType());
    });
    module.walk([&](Operation *op) {
        if (auto c = dyn_cast<cir::CastOp>(op)) {
            // A pointer to the record made from anything but an allocation
            // or null names memory some other type may read; turned into
            // anything, it may only go to free.
            if (Type r = pointerTo(c.getResult().getType())) {
                Value src = traceToLocalRoot(c.getSrc());
                auto call = src.getDefiningOp<cir::CallOp>();
                const bool fresh = (call && isAllocator(lookupCallee(call))) || isNullPointer(src);
                if (c.getKind() != cir::CastKind::bitcast || !fresh) rejected.insert(r);
            } else if (Type r = mentioned(c.getResult().getType())) {
                rejected.insert(r);
            }
            if (Type r = mentioned(c.getSrc().getType())) {
                bool onlyFree = c.getKind() == cir::CastKind::bitcast && pointerTo(c.getSrc().getType());
                for (Operation *u : c.getResult().getUsers()) {
                    auto call = dyn_cast<cir::CallOp>(u);
                    cir::FuncOp callee = call ? lookupCallee(call) : cir::FuncOp();
                    if (deallocationKind(callee) != AllocKind::Malloc) onlyFree = false;
                }
                if (!onlyFree) rejected.insert(r);
            }
            return;
        }
        if (auto call = dyn_cast<cir::CallOp>(op)) {
            // Handed to code the module does not show.
            cir::FuncOp callee = lookupCallee(call);
            const bool shown = callee && !callee.getBody().empty();
            const bool spawn = callee && getSemanticKind(callee) == SemanticOpKind::ThreadSpawn;
            if (shown || spawn || deallocationKind(callee) == AllocKind::Malloc) return;
            for (Value o : call.getOperands())
                if (Type r = mentioned(o.getType())) rejected.insert(r);
            for (Type t : call->getResultTypes())
                if (Type r = mentioned(t)) rejected.insert(r);
            return;
        }
        if (auto ld = dyn_cast<cir::LoadOp>(op)) {
            // A whole value of the record goes only into another of them.
            if (Type r = held(ld.getType()); r && ld.getType() == r) {
                for (Operation *u : ld->getUsers()) {
                    auto st = dyn_cast<cir::StoreOp>(u);
                    if (!st || st.getValue() != ld.getResult() || pointerTo(st.getAddr().getType()) != r)
                        rejected.insert(r);
                }
            }
            return;
        }
        if (auto st = dyn_cast<cir::StoreOp>(op)) {
            if (Type r = held(st.getValue().getType()); r && st.getValue().getType() == r)
                entryRecordStores_[r].push_back(st);
            return;
        }
        if (auto cp = dyn_cast<cir::CopyOp>(op)) {
            if (Type r = pointerTo(cp.getDst().getType())) entryRecordCopies_[r].push_back(cp);
            return;
        }
    });
    // The field itself: stored with a named function or null, loaded only
    // to compare or to hand to a spawn as its entry, its address going
    // nowhere else.
    std::function<bool(Value, unsigned)> loadedForSpawn = [&](Value v, unsigned depth) -> bool {
        if (depth > 4) return false;
        for (OpOperand &use : v.getUses()) {
            Operation *u = use.getOwner();
            if (isa<cir::CmpOp>(u)) continue;
            if (auto c = dyn_cast<cir::CastOp>(u)) {
                if (c.getKind() != cir::CastKind::bitcast || !loadedForSpawn(c.getResult(), depth + 1)) return false;
                continue;
            }
            auto call = dyn_cast<cir::CallOp>(u);
            cir::FuncOp callee = call ? lookupCallee(call) : cir::FuncOp();
            if (!callee || getSemanticKind(callee) != SemanticOpKind::ThreadSpawn || isStdThreadStart(callee) ||
                use.getOperandNumber() != spawnEntryOperand(call))
                return false;
        }
        return true;
    };
    llvm::DenseSet<std::pair<Type, unsigned>> bad;
    module.walk([&](cir::GetMemberOp gm) {
        cir::RecordType rec = recordAt(gm.getAddr());
        auto it = rec ? cands.find({rec, gm.getIndex()}) : cands.end();
        if (it == cands.end()) return;
        for (OpOperand &use : gm.getResult().getUses()) {
            Operation *u = use.getOwner();
            if (auto ld = dyn_cast<cir::LoadOp>(u)) {
                if (!loadedForSpawn(ld.getResult(), 0)) bad.insert(it->first);
                continue;
            }
            if (auto st = dyn_cast<cir::StoreOp>(u); st && st.getAddr() == gm.getResult()) {
                if (resolveFunctionOperand(st.getValue()) || isNullPointer(st.getValue()))
                    it->second.stores.push_back(st);
                else
                    bad.insert(it->first);
                continue;
            }
            bad.insert(it->first);
        }
    });
    for (auto &[key, field] : cands) {
        if (rejected.contains(key.first) || bad.contains(key)) continue;
        entryFieldKeys_.insert(key);
        (*entryFields_)[key] = std::move(field);
    }
}

cir::GetMemberOp ThreadInstanceWalk::entryFieldFunctions(Value v, llvm::SmallVectorImpl<cir::FuncOp> &out) const {
    auto ld = traceToRoot(v).getDefiningOp<cir::LoadOp>();
    auto gm = ld ? traceToLocalRoot(ld.getAddr()).getDefiningOp<cir::GetMemberOp>() : cir::GetMemberOp();
    auto pt = gm ? dyn_cast<cir::PointerType>(gm.getAddr().getType()) : cir::PointerType();
    if (!pt) return {};
    if (!entryFields_) computeEntryFields();
    auto it = entryFields_->find({pt.getPointee(), gm.getIndex()});
    if (it == entryFields_->end()) return {};
    for (cir::StoreOp st : it->second.stores)
        if (cir::FuncOp f = resolveFunctionOperand(st.getValue()); f && !llvm::is_contained(out, f))
            out.push_back(f);
    return gm;
}

void ThreadInstanceWalk::resolveEntries(Value v, Instance *inst, llvm::SmallVectorImpl<cir::FuncOp> &out) const {
    if (cir::FuncOp f = resolveEntry(v, inst)) {
        out.push_back(f);
        return;
    }
    llvm::SmallVector<cir::FuncOp, 4> all, mine;
    cir::GetMemberOp gm = entryFieldFunctions(v, all);
    if (!gm) return;
    const std::pair<Type, unsigned> key{cast<cir::PointerType>(gm.getAddr().getType()).getPointee(), gm.getIndex()};
    auto it = entryFields_->find(key);
    auto add = [](llvm::SmallVectorImpl<cir::FuncOp> &to, cir::FuncOp f) {
        if (f && !llvm::is_contained(to, f)) to.push_back(f);
    };
    // The object the spawn reads, and every store into that field of it,
    // read without a call string: an allocation or a slot is one root
    // whoever stores. A copy into it carries what is already there, when
    // it copies from the same object; from another, or from somewhere
    // the walk cannot place, the object is not told apart.
    auto rootOf = [&](Value p, Instance *at) -> Operation * {
        llvm::SmallVector<Place, 4> pls = resolvePlaces(p, at);
        return pls.size() == 1 ? pls.front().root : nullptr;
    };
    Operation *here = rootOf(gm.getAddr(), inst);
    bool told = here != nullptr;
    for (cir::StoreOp st : it->second.stores) {
        if (!told) break;
        auto sg = traceToLocalRoot(st.getAddr()).getDefiningOp<cir::GetMemberOp>();
        Operation *r = sg ? rootOf(sg.getAddr(), nullptr) : nullptr;
        if (!r) told = false;
        else if (r == here) add(mine, resolveFunctionOperand(st.getValue()));
    }
    for (cir::CopyOp cp : entryRecordCopies_.lookup(key.first)) {
        if (!told) break;
        Operation *d = rootOf(cp.getDst(), nullptr);
        if (!d) told = false;
        else if (d == here && rootOf(cp.getSrc(), nullptr) != here) told = false;
    }
    for (cir::StoreOp st : entryRecordStores_.lookup(key.first)) {
        if (!told) break;
        Operation *d = rootOf(st.getAddr(), nullptr);
        auto src = st.getValue().getDefiningOp<cir::LoadOp>();
        if (!d) told = false;
        else if (d == here && (!src || rootOf(src.getAddr(), nullptr) != here)) told = false;
    }
    for (cir::FuncOp f : (told && !mine.empty()) ? mine : all) out.push_back(f);
}

// Whether a function's address, once taken, goes nowhere but into the entry
// operand of a spawn -- directly, or through parameters of functions that
// pass it on, as memcached's create_worker(func, arg) does. Such a function
// runs as the thread that spawn starts, which the walk resolves through the
// call chain; it is not a function that may run anywhere.
static bool flowsOnlyToSpawnEntry(Value v, unsigned depth, Operation *skip, const EntryFieldSet *entryFields) {
    if (depth > 8) return false;
    for (OpOperand &use : v.getUses()) {
        Operation *user = use.getOwner();
        if (user == skip) continue;
        // Stored into a field that only ever reaches a spawn as its entry:
        // ferret's thread pool takes `{attr, start_routine, arg}`
        // descriptors and starts each start_routine. resolveEntries reads
        // the field back at every such spawn.
        if (auto st = dyn_cast<cir::StoreOp>(user); st && entryFields && st.getValue() == v)
            if (auto gm = traceToLocalRoot(st.getAddr()).getDefiningOp<cir::GetMemberOp>()) {
                auto pt = dyn_cast<cir::PointerType>(gm.getAddr().getType());
                if (pt && entryFields->contains({pt.getPointee(), gm.getIndex()})) continue;
            }
        if (auto c = dyn_cast<cir::CastOp>(user)) {
            // The same casts traceToLocalRoot follows backwards: through an
            // integer round trip the entry can no longer be resolved at the
            // spawn, so it must count as an address taken, or the thread is
            // lost on both sides.
            if (c.getKind() != cir::CastKind::bitcast && c.getKind() != cir::CastKind::array_to_ptrdecay)
                return false;
            if (!flowsOnlyToSpawnEntry(user->getResult(0), depth + 1, nullptr, entryFields)) return false;
            continue;
        }
        if (auto call = dyn_cast<cir::CallOp>(user)) {
            cir::FuncOp callee = lookupCallee(call);
            if (!callee) return false;
            const unsigned idx = use.getOperandNumber();
            if (getSemanticKind(callee) == SemanticOpKind::ThreadSpawn) {
                if (idx != spawnEntryOperand(call)) return false;
                continue;
            }
            // The callable of a std::thread: the thread runs it, and the
            // walk finds it again from the constructor's call sites, so
            // the two readings must agree on what can be read.
            if (isStdThreadCtor(callee)) {
                llvm::SmallVector<cir::FuncOp, 4> cands;
                if (idx != 1 || !callableSources(call.getOperand(1), 0, cands)) return false;
                continue;
            }
            if (getSemanticKind(callee) != SemanticOpKind::Unknown || callee.getBody().empty() ||
                idx >= callee.getNumArguments())
                return false;
            if (!flowsOnlyToSpawnEntry(callee.getArgument(idx), depth + 1, nullptr, entryFields)) return false;
            continue;
        }
        // A member-pointer constant copied into a temporary: the temporary
        // may go nowhere but a std::thread constructor.
        if (auto cp = dyn_cast<cir::CopyOp>(user)) {
            auto slot = cp.getDst().getDefiningOp<cir::AllocaOp>();
            if (cp.getSrc() != v || !slot) return false;
            if (!flowsOnlyToSpawnEntry(slot.getResult(), depth + 1, user)) return false;
            continue;
        }
        if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user)) continue;
        // A parameter spilled to its slot at -O0: follow the loads -- but
        // only where resolveEntry will follow them too, which is where
        // traceToRoot takes the slot for a single assignment (one store, in
        // the slot's own block, before every load). With a looser rule here
        // a function assigned to a pointer inside an `if` was declared "only
        // a spawn entry", while the spawn itself could not be resolved, and
        // the thread vanished from the walk altogether.
        if (auto st = dyn_cast<cir::StoreOp>(user)) {
            auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
            if (!slot || st.getValue() != v) return false;
            for (Operation *u : slot->getUsers()) {
                if (u == user) continue;
                if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) continue;
                // The slot itself handed to a std::thread constructor, which
                // takes its callable by reference.
                if (auto call = dyn_cast<cir::CallOp>(u)) {
                    llvm::SmallVector<cir::FuncOp, 4> cands;
                    if (!isStdThreadCtor(lookupCallee(call)) || call.getNumOperands() < 2 ||
                        call.getOperand(1) != slot.getResult() || !callableSources(slot.getResult(), 0, cands))
                        return false;
                    continue;
                }
                auto ld = dyn_cast<cir::LoadOp>(u);
                if (!ld || traceToRoot(ld.getResult()) != traceToRoot(v) ||
                    !flowsOnlyToSpawnEntry(ld.getResult(), depth + 1))
                    return false;
            }
            continue;
        }
        return false;
    }
    return true;
}

// The cap bounds every instance, roots included: an earlier version added
// roots unchecked, so with a small cap the passes gave verdicts over more
// instances than the cap allowed and never said they had given up.
Instance *ThreadInstanceWalk::addIfRoom(Instance inst) {
    if (instances_.size() >= cap_) { capExceeded_ = true; return nullptr; }
    return &addInstance(std::move(inst));
}

// Remarks are held back until the walk is over: past the cap the passes
// print one line and give up, and a page of remarks before it only buries
// that line. One remark per operation, however many instances reach it.
void ThreadInstanceWalk::noteRemark(Operation *at, const llvm::Twine &msg) {
    if (!remarkedAt_.insert(at).second) return;
    pendingRemarks_.emplace_back(at, msg.str());
}

void ThreadInstanceWalk::addRootsForModule() {
    // A global constructor that starts a thread ends the start-up phase
    // before main begins.
    bool ctorSpawns = false;
    if (auto ctors = module_->getAttrOfType<ArrayAttr>("cir.global_ctors"))
        for (Attribute a : ctors)
            if (auto ctor = dyn_cast<cir::GlobalCtorAttr>(a))
                if (auto f = symbolIn<cir::FuncOp>(module_, ctor.getName()))
                    if (!f.getBody().empty() && canSpawn(f)) ctorSpawns = true;

    // main, once, on the main thread.
    if (auto mainFn = symbolIn<cir::FuncOp>(module_, "main"))
        if (!mainFn.getBody().empty())
            if (Instance *m = addIfRoom({mainFn, nextThread_++, Mult::One, Mult::One, nullptr, nullptr, false,
                                         !ctorSpawns}))
                m->threadCount = m->execCount = Count::one();
    const unsigned mainThread = nextThread_ ? 0 : nextThread_++;

    // Global constructors run once each, on the main thread, before main.
    // If one of them starts a thread, none of them is taken for start-up:
    // their order is the linker's and the priorities', and a constructor
    // that runs after the spawning one writes while the thread runs.
    if (auto ctors = module_->getAttrOfType<ArrayAttr>("cir.global_ctors")) {
        for (Attribute a : ctors) {
            auto ctor = dyn_cast<cir::GlobalCtorAttr>(a);
            if (!ctor) continue;
            if (auto f = symbolIn<cir::FuncOp>(module_, ctor.getName()))
                if (!f.getBody().empty())
                    if (Instance *c = addIfRoom({f, mainThread, Mult::One, Mult::One, nullptr, nullptr, false,
                                                 !ctorSpawns}))
                        c->threadCount = c->execCount = Count::one();
        }
    }

    // Global destructors (__attribute__((destructor))) run once each, when
    // the program exits: on the thread that calls exit, which need not be
    // main's, while the threads still running run. Each is a thread of its
    // own to the walk.
    if (auto dtors = module_->getAttrOfType<ArrayAttr>("cir.global_dtors"))
        for (Attribute a : dtors)
            if (auto dtor = dyn_cast<cir::GlobalDtorAttr>(a))
                if (auto f = symbolIn<cir::FuncOp>(module_, dtor.getName()))
                    if (!f.getBody().empty() && relevant_(f))
                        if (Instance *d = addIfRoom({f, nextThread_++, Mult::One, Mult::One, nullptr, nullptr, false,
                                                     false}))
                            d->threadCount = d->execCount = Count::one();

    // Address-taken functions may run anywhere, any number of times.
    module_.walk([&](cir::FuncOp f) {
        if (f.getBody().empty()) return;
        if (getSemanticKind(f) != SemanticOpKind::Unknown) return;   // shim bodies carry no wtc ops
        if (isAddressTaken(f) && !calledIndirectly_.contains(f) && relevant_(f)) {
            if (Instance *root = addIfRoom({f, nextThread_++, Mult::Many, Mult::Many, nullptr, nullptr, true, false})) {
                root->manyRoot = "its address is taken, so it may run on any thread";
                noteRemark(f, "wtc: address of this function is taken; it is treated as callable "
                              "from any thread, any number of times");
            }
        }
    });
}

void ThreadInstanceWalk::expand(Instance &inst) {
    cir::FuncOp f = inst.func;
    // A function this instance calls, on the same thread.
    auto addCallee = [&](cir::CallOp call, cir::FuncOp callee) {
        bool known;
        const Mult site = siteMult(call.getOperation(), f, known);
        const Mult m = join(inst.execMult, site);
        const bool certainlyMany = (inst.execMult == Mult::Many && !inst.execUnknown) ||
                                   (known && site == Mult::Many);
        if (Instance *child = addIfRoom({callee, inst.thread, inst.threadMult, m, call, &inst,
                                         inst.speculative,
                                         inst.startup && !spawnPrecedes(call.getOperation(), f)})) {
            child->execUnknown = !certainlyMany && (!known || inst.execUnknown);
            child->perhaps = inst.perhaps || indirectCalls_.contains(call);
            child->countLoop = inst.countLoop;
            child->countLoopInst = inst.countLoopInst;
            child->threadCount = inst.threadCount;
            child->execCount = inst.execCount * siteCount(call.getOperation(), f);
            // In an unstructured function that can spawn, "no spawn precedes
            // this call" is a guess: the goto may jump over the spawn or
            // back behind it.
            child->startupUnknown = inst.startupUnknown ||
                                    (inst.startup && isUnstructured(f) && canSpawn(f));
        }
    };
    f.walk([&](cir::CallOp call) {
        cir::FuncOp callee = lookupCallee(call);
        if (!callee) {
            if (auto known = indirectCalls_.find(call); known != indirectCalls_.end())
                for (Operation *t : known->second)
                    if (relevant_(cast<cir::FuncOp>(t))) addCallee(call, cast<cir::FuncOp>(t));
            // Indirect: its other targets are roots, except inside a std::thread's
            // invoker, where the call runs the callable the constructor was
            // handed -- read through this instance's own chain when it can
            // be, else every callable any site hands that constructor.
            computeInvokeTargets();
            auto it = invokeTargets_.find(f.getOperation());
            if (it == invokeTargets_.end()) return;
            llvm::SmallVector<cir::FuncOp, 4> targets;
            const Instance *start = &inst;
            while (start->parent && start->parent->thread == start->thread) start = start->parent;
            if (start->site && isStdThreadStart(lookupCallee(start->site)) && start->parent &&
                start->parent->func.getNumArguments() > 1)
                if (cir::FuncOp one = resolveCallable(start->parent->func.getArgument(1), start->parent))
                    targets.push_back(one);
            if (targets.empty() && !it->second.unresolved)
                for (Operation *t : it->second.funcs) targets.push_back(cast<cir::FuncOp>(t));
            if (targets.empty()) {
                noteRemark(call, "wtc: spawn target could not be resolved to a function in this module");
                return;
            }
            for (cir::FuncOp t : targets)
                if (!t.getBody().empty() && relevant_(t)) addCallee(call, t);
            return;
        }
        const SemanticOpKind kind = getSemanticKind(callee);
        if (kind == SemanticOpKind::ThreadSpawn) {
            llvm::SmallVector<cir::FuncOp, 2> entries;
            if (isStdThreadStart(callee)) {
                if (cir::FuncOp e = stdThreadEntry(call)) entries.push_back(e);
            } else {
                const unsigned k = spawnEntryOperand(call);
                if (k >= call.getNumOperands()) return;
                resolveEntries(call.getOperand(k), &inst, entries);
            }
            // One of several entries may be another file's: it starts nothing
            // here, and those with a body here start their threads all the
            // same. Handing them to the spawn is no address taken, so nothing
            // else accounts for them.
            if (entries.empty() || llvm::any_of(entries, [](cir::FuncOp e) { return e.getBody().empty(); }))
                noteRemark(call, "wtc: spawn target could not be resolved to a function in this module");
            for (cir::FuncOp entry : entries) {
                if (entry.getBody().empty() || !relevant_(entry)) continue;
                // A site whose multiplicity is a guess (a goto in this function,
                // no loop around the site) makes the child's count unknown rather
                // than many: an earlier version took the guess, so one spawn
                // below a goto in main stood for many threads and every store
                // they made was "repeated".
                // The multiplicity keeps the guess -- a client that must assume
                // the worst, such as the queue analysis, reads Many -- and the
                // instance records that it is one, so a client that would turn
                // Many into a claim can decline to.
                bool known;
                const Mult site = siteMult(call.getOperation(), f, known);
                const Mult m = join(inst.execMult, site);
                const bool certainlyMany = (inst.execMult == Mult::Many && !inst.execUnknown) ||
                                           (known && site == Mult::Many);
                if (Instance *child = addIfRoom({entry, nextThread_++, m, m, call, &inst,
                                                 inst.speculative, false})) {
                    child->execUnknown = !certainlyMany && (!known || inst.execUnknown);
                    child->perhaps = inst.perhaps;
                    child->countLoop = countingLoop(call.getOperation(), inst, &child->countLoopInst);
                    child->threadCount = child->execCount = inst.execCount * siteCount(call.getOperation(), f);
                }
                // rte_eal_mp_remote_launch(f, arg, CALL_MAIN) also runs f on the
                // calling lcore once the workers are started; SKIP_MAIN (0) does
                // not, and a flag that is not a constant is read as CALL_MAIN.
                if (callee.getSymName() == "rte_eal_mp_remote_launch") {
                    const unsigned c = firstRealOperand(call) + 2;
                    auto k = c < call.getNumOperands() ? call.getOperand(c).getDefiningOp<cir::ConstantOp>()
                                                       : cir::ConstantOp();
                    auto v = k ? dyn_cast<cir::IntAttr>(k.getValue()) : cir::IntAttr();
                    if (!v || v.getSInt() != 0) addCallee(call, entry);
                }
            }
            return;
        }
        if (kind != SemanticOpKind::Unknown) return;           // shim functions: nothing inside
        if (callee.getBody().empty()) return;                  // a declaration
        if (!relevant_(callee)) return;
        addCallee(call, callee);
    });
}

bool ThreadInstanceWalk::isDead(cir::FuncOp f) {
    if (!mayBeCalled_) return false;
    if (!live_) {
        live_.emplace();
        llvm::SmallVector<Operation *, 64> work;
        auto mark = [&](Operation *o) {
            if (o && live_->insert(o).second) work.push_back(o);
        };
        // Every reference to a symbol counts, a call or not, by the function
        // it is in; one outside any function (a vtable, a table of handlers,
        // llvm.used) is live, whether or not anything reads it.
        SymbolTable symbols(module_);
        llvm::DenseMap<Operation *, llvm::SmallVector<Operation *, 4>> refers;
        if (auto uses = SymbolTable::getSymbolUses(&module_.getBodyRegion()))
            for (const SymbolTable::SymbolUse &use : *uses) {
                Operation *to = symbols.lookup(use.getSymbolRef().getRootReference());
                if (!isa_and_nonnull<cir::FuncOp>(to)) continue;
                Operation *user = use.getUser();
                Operation *in = isa<cir::FuncOp>(user) ? user : user->getParentOfType<cir::FuncOp>().getOperation();
                if (in) refers[in].push_back(to);
                else mark(to);
            }
        for (llvm::StringRef list : {"cir.global_ctors", "cir.global_dtors"})
            if (auto a = module_->getAttrOfType<ArrayAttr>(list))
                for (Attribute x : a) {
                    if (auto c = dyn_cast<cir::GlobalCtorAttr>(x)) mark(symbols.lookup(c.getName()));
                    if (auto d = dyn_cast<cir::GlobalDtorAttr>(x)) mark(symbols.lookup(d.getName()));
                }
        for (cir::FuncOp g : module_.getOps<cir::FuncOp>())
            if (g.getSymName() == "main" || g->hasAttr("section") || mayBeCalled_(g)) mark(g);
        while (!work.empty()) {
            Operation *o = work.pop_back_val();
            if (auto it = refers.find(o); it != refers.end())
                for (Operation *to : it->second) mark(to);
        }
    }
    return !live_->contains(f);
}

void ThreadInstanceWalk::addOrphanRoots() {
    // Externally visible functions with a body that nothing here calls may
    // be called by another translation unit, on any thread. "Nothing here
    // calls it" is read from accounted-for code: what the walk reached,
    // the std::thread constructors (the shim's spawn instantiates one in a
    // body the walk does not enter, and it was being taken for a thread no
    // one accounts for, started by anyone, any number of times), the
    // _M_run entries those constructors resolved to, and, by name,
    // everything any of them calls. A function called only from dead code
    // stays an orphan: that caller is no account of it.
    computeInvokeTargets();
    llvm::DenseSet<Operation *> accounted(reachedFuncs_.begin(), reachedFuncs_.end());
    llvm::SmallVector<Operation *, 64> work(reachedFuncs_.begin(), reachedFuncs_.end());
    module_.walk([&](cir::FuncOp f) {
        if (f.getBody().empty()) return;
        if ((isStdThreadCtor(f) || resolvedRuns_.contains(f.getOperation())) &&
            accounted.insert(f.getOperation()).second)
            work.push_back(f.getOperation());
    });
    while (!work.empty()) {
        auto f = cast<cir::FuncOp>(work.pop_back_val());
        f.walk([&](cir::CallOp call) {
            cir::FuncOp callee = lookupCallee(call);
            if (callee && !callee.getBody().empty() && accounted.insert(callee.getOperation()).second)
                work.push_back(callee.getOperation());
        });
    }
    // A function this unit calls is a root too when another unit may call
    // it as well (setCallableElsewhere): its callers here are no account
    // of the threads it runs on.
    module_.walk([&](cir::FuncOp f) {
        if (f.getBody().empty()) return;
        if (getSemanticKind(f) != SemanticOpKind::Unknown) return;
        const auto linkage = f.getLinkage();
        if (linkage == cir::GlobalLinkageKind::InternalLinkage ||
            linkage == cir::GlobalLinkageKind::PrivateLinkage)
            return;
        const bool orphan = !accounted.count(f.getOperation());
        if (!orphan && !(callableElsewhere_ && callableElsewhere_(f))) return;
        if (orphan && isDead(f)) return;
        if (!relevant_(f)) return;
        if (Instance *root = addIfRoom({f, nextThread_++, Mult::Many, Mult::Many, nullptr, nullptr, true, false}))
            root->manyRoot = orphan ? "nothing in this translation unit calls it"
                                    : "another translation unit may call it";
    });
}

void ThreadInstanceWalk::run(llvm::function_ref<void(Instance &)> visit,
                             llvm::function_ref<void(cir::FuncOp)> onRecursion) {
    const SymbolNames names(module_);
    auto step = [&](Instance &inst) {
        // Recursion: the chain already holds this function. The first
        // recurrence is visited and expanded once more, standing for many
        // runs (or, when a spawn closed the cycle, many threads), so that
        // what the recursive call reaches is seen -- an earlier version
        // skipped it and lost every access the recursive call made to
        // objects the outer call did not touch, and a worker that spawned
        // itself through a helper lost the helper's writes. The second
        // recurrence is visited and not expanded, which bounds the walk.
        bool seen = false;
        for (Instance *p = inst.parent; p; p = p->parent)
            if (p->func == inst.func) { seen = true; break; }
        if (seen) {
            onRecursion(inst.func);
            inst.recurring = true;
            // A recurrence through a spawn starts threads the loop does not
            // count; one through a call stays on the thread the loop
            // started, and that thread is still one per iteration.
            if (inst.site && getSemanticKind(lookupCallee(inst.site)) == SemanticOpKind::ThreadSpawn) {
                inst.countLoop = nullptr;
                inst.countLoopInst = nullptr;
                inst.threadMult = inst.execMult = Mult::Many;
                inst.threadCount = inst.execCount = Count::unbounded();
            } else {
                inst.execMult = Mult::Many;
                inst.execCount = Count::unbounded();
            }
            // Each function's recurrence is expanded once in the whole walk:
            // unrolling every cycle once per path made the walk exponential
            // in the size of a mutually recursive group.
            // Once per function, thread and phase: the walk is breadth-first,
            // so keyed by function alone the one unrolling went to the
            // shallowest recurrence, a start-up call, and a worker's
            // recursive writes were never seen.
            // A recurrence through a spawn starts a new thread each time, so
            // keyed by thread it would unroll forever; once per function is
            // right for it, since the chain of threads is one thing.
            const bool viaSpawn = inst.site && getSemanticKind(lookupCallee(inst.site)) == SemanticOpKind::ThreadSpawn;
            const uint64_t key = viaSpawn ? ~uint64_t(0)
                                          : ((uint64_t(inst.thread) << 2) | (inst.startup ? 2 : 0) |
                                             (inst.startupUnknown ? 1 : 0));
            if (!expandedRecurrence_.insert({inst.func.getOperation(), key}).second) {
                // Visited, not expanded: what this recurrence's calls reach
                // with its own arguments is not in the walk, and may be an
                // object the expanded one did not touch.
                inst.truncated = true;
                visit(inst);
                return;
            }
        }
        expand(inst);
        visit(inst);
    };

    addRootsForModule();
    // Breadth-first; instances are appended while iterating, in deterministic
    // module order, so the index loop is the queue. Orphan roots are added
    // once the first wave has settled, and the loop resumes where it left
    // off to process them and whatever they reach.
    size_t next = 0;
    for (; next < instances_.size(); ++next) step(instances_[next]);
    addOrphanRoots();
    for (; next < instances_.size(); ++next) step(instances_[next]);

    if (capExceeded_) return;
    for (auto &[at, msg] : pendingRemarks_) {
        at->emitRemark() << msg;
        ++remarks_;
    }
}
