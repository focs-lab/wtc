#include "WTC/Transforms/WaitLoops.h"

#include "WTC/Transforms/LiftNames.h"
#include "WTC/Transforms/Utils.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVectorExtras.h"
#include "llvm/ADT/StringSwitch.h"

#include <optional>

using namespace mlir;

namespace mlir::wtc {

bool isLoop(Operation *op) { return isa<cir::WhileOp, cir::DoWhileOp, cir::ForOp>(op); }

// A loop with no fixed count. The library's assertions are
// do { ... } while (false).
bool goesRound(Operation *op) {
    if (auto l = dyn_cast<cir::ForOp>(op)) return loopTrips(l).isUnbounded();
    if (auto d = dyn_cast<cir::DoWhileOp>(op)) {
        auto c = dyn_cast<cir::ConditionOp>(d.getCond().front().getTerminator());
        Value v = c ? c.getCondition() : Value();
        while (auto cast = v ? v.getDefiningOp<cir::CastOp>() : cir::CastOp()) v = cast.getSrc();
        auto k = v ? v.getDefiningOp<cir::ConstantOp>() : cir::ConstantOp();
        if (auto b = k ? dyn_cast<cir::BoolAttr>(k.getValue()) : cir::BoolAttr()) return b.getValue();
        auto n = k ? dyn_cast<cir::IntAttr>(k.getValue()) : cir::IntAttr();
        return !n || !n.getValue().isZero();
    }
    return isa<cir::WhileOp>(op);
}


bool jumpsOnce(Operation *f) {
    llvm::SmallVector<cir::GotoOp> jumps;
    f->walk([&](cir::GotoOp j) { jumps.push_back(j); });
    if (jumps.empty()) return true;
    cir::LabelOp to;
    f->walk([&](cir::LabelOp l) {
        if (l.getLabel() == jumps.front().getLabel()) to = l;
    });
    if (!to || llvm::any_of(jumps, [&](cir::GotoOp j) { return j.getLabel() != to.getLabel(); })) return false;
    for (Operation *p = to; p != f; p = p->getParentOp())
        if (goesRound(p)) return false;
    return llvm::all_of(jumps, [&](cir::GotoOp j) {
        bool passed = false, ahead = false;
        f->walk<WalkOrder::PreOrder>([&](Operation *op) {
            passed |= op == j.getOperation();
            if (op == to.getOperation()) ahead = passed;
        });
        if (ahead) return true;
        for (Operation *p = j; p != f; p = p->getParentOp())
            if (auto i = dyn_cast<cir::IfOp>(p->getParentOp()); i && i->isProperAncestor(to))
                return !p->getParentRegion()->isAncestor(to->getParentRegion());
        return false;
    });
}

// A call that comes back with a lock held.
bool takesLock(cir::FuncOp f) {
    if (!f) return false;
    const StringRef n = f.getSymName();
    if (f.getBody().empty() || !isSystemFunction(f))
        return ((n.starts_with("pthread_mutex_") || n.starts_with("pthread_rwlock_") || n.starts_with("pthread_spin_") ||
                 n.starts_with("mtx_")) &&
                n.contains("lock") && !n.contains("unlock")) ||
               (n.starts_with("sem_") && n.contains("wait")) || n == "flock" || n == "lockf" || n == "flockfile" ||
               n == "ftrylockfile";
    const Name name = nameOf(n);
    const StringRef last(name.base);
    return last == "lock" || last == "try_lock" || last == "lock_shared" || last == "try_lock_shared" ||
           last.starts_with("try_lock_") || last == "lock_guard" || last == "unique_lock" || last == "scoped_lock" ||
           last == "shared_lock";
}

namespace {

// and pointers followed from it.
struct Place {
    const void *base = nullptr;
    bool global = false;
    llvm::SmallVector<unsigned, 4> path;
    static constexpr unsigned kFollowed = ~0u;
    cir::AllocaOp slot = {};  // the variable, one of a function's own
    bool local() const { return slot && !llvm::is_contained(path, kFollowed); }

    // One names a part of the other, or what is reached through it.
    bool meets(const Place &o) const {
        if (!base || !o.base) return true;
        const size_t n = std::min(path.size(), o.path.size());
        return base == o.base && ArrayRef(path).take_front(n) == ArrayRef(o.path).take_front(n);
    }
};

static Place placeOf(Value v, unsigned depth = 0) {
    Operation *d = v ? v.getDefiningOp() : nullptr;
    if (!d || depth > 16) return {v ? v.getAsOpaquePointer() : nullptr, false, {}, {}};
    if (auto gg = dyn_cast<cir::GetGlobalOp>(d)) return {gg.getNameAttr().getAttr().getAsOpaquePointer(), true, {}, {}};
    // The address of a global, or of a part of one, as a constant.
    if (auto k = dyn_cast<cir::ConstantOp>(d))
        if (auto view = dyn_cast<cir::GlobalViewAttr>(k.getValue()))
            return {view.getSymbol().getRootReference().getAsOpaquePointer(), true, {}, {}};
    if (auto gm = dyn_cast<cir::GetMemberOp>(d)) {
        Place p = placeOf(gm.getAddr(), depth + 1);
        p.path.push_back(static_cast<unsigned>(gm.getIndex()));
        return p;
    }
    if (auto ld = dyn_cast<cir::LoadOp>(d)) {
        Place p = placeOf(ld.getAddr(), depth + 1);
        p.path.push_back(Place::kFollowed);
        return p;
    }
    if (isa<cir::CastOp, cir::GetElementOp, cir::PtrStrideOp, cir::BaseClassAddrOp, cir::DerivedClassAddrOp>(d))
        return placeOf(d->getOperand(0), depth + 1);
    Place p{v.getAsOpaquePointer(), false, {}, {}};
    p.slot = dyn_cast<cir::AllocaOp>(d);
    return p;
}

// Where a thread says that it has nothing to do. The consumer hands back
// there (WTCFuse.cpp renames them).
static bool handsBack(StringRef n) {
    return llvm::StringSwitch<bool>(n)
        .Cases({"sched_yield", "sleep", "usleep", "nanosleep", "clock_nanosleep"}, true)
        .Cases({"poll", "ppoll", "select", "pselect", "epoll_wait", "epoll_pwait"}, true)
        .Default(false);
}

static Value uncast(Value v) {
    while (auto c = v.getDefiningOp<cir::CastOp>()) v = c.getSrc();
    return v;
}

// a && b, and a || b, as they are written out.
struct Junction {
    bool both;
    Value a, b;
};
static std::optional<Junction> junction(Value v) {
    auto t = v.getDefiningOp<cir::TernaryOp>();
    if (!t || t.getTrueRegion().empty() || t.getFalseRegion().empty()) return std::nullopt;
    auto given = [](Region &r) {
        auto y = dyn_cast<cir::YieldOp>(r.front().getTerminator());
        return y && y->getNumOperands() == 1 ? y->getOperand(0) : Value();
    };
    auto is = [](Value v, bool b) {
        auto k = v ? v.getDefiningOp<cir::ConstantOp>() : cir::ConstantOp();
        auto a = k ? dyn_cast<cir::BoolAttr>(k.getValue()) : cir::BoolAttr();
        return a && a.getValue() == b;
    };
    const Value yes = given(t.getTrueRegion()), no = given(t.getFalseRegion());
    if (yes && is(no, false)) return Junction{true, t.getCond(), yes};
    if (no && is(yes, true)) return Junction{false, t.getCond(), no};
    return std::nullopt;
}

// Whether a loop is sure to end, and whether an answer comes with the tries.
class LoopEnds {
public:
    explicit LoopEnds(Operation *root) : root(root) {
        root->walk([&](Operation *op) {
            if (auto st = dyn_cast<cir::StoreOp>(op)) return stores.push_back({placeOf(st.getAddr()), op, st.getValue()});
        });
    }

    // Whether the loop is sure to end: it goes on only while something it
    // counts by itself, in every round, is short of what stays the same.
    bool sure() {
        bool any = false;
        root->walk([&](cir::ConditionOp c) { any |= c->getParentOp() == root && counted(c.getCondition(), true); });
        return any;
    }

    // Whether an answer comes with the tries: both of a && b must.
    bool comes(Value v, bool want) {
        Operation *d = v.getDefiningOp();
        if (isa_and_nonnull<cir::NotOp>(d)) return comes(d->getOperand(0), !want);
        if (isa_and_nonnull<cir::CastOp, cir::ExpectOp>(d)) return comes(d->getOperand(0), want);
        if (auto j = junction(v))
            return j->both == want ? comes(j->a, want) && comes(j->b, want) : comes(j->a, want) || comes(j->b, want);
        if (!isa_and_nonnull<cir::CmpOp>(d)) return false;
        using K = cir::CmpOpKind;
        K kind = cast<cir::CmpOp>(d).getKind();
        Value count = d->getOperand(0), end = d->getOperand(1);
        if (!few(end)) {
            std::swap(count, end);
            kind = mirrored(kind);
        }
        if (!few(end)) return false;
        if (!want) kind = contrary(kind);
        count = uncast(count);
        // Every so many of them, whichever way it goes.
        if (Operation *o = count.getDefiningOp(); isa_and_nonnull<cir::RemOp, cir::AndOp>(o))
            return tried(uncast(o->getOperand(0))) != 0;
        const int way = tried(count);
        if (kind == K::gt || kind == K::ge) return way > 0;
        if (kind == K::lt || kind == K::le) return way < 0;
        return kind == K::ne && way != 0;
    }

private:
    using Kind = cir::CmpOpKind;
    static Kind mirrored(Kind k) {
        return k == Kind::lt ? Kind::gt : k == Kind::gt ? Kind::lt : k == Kind::le ? Kind::ge : k == Kind::ge ? Kind::le : k;
    }
    static Kind contrary(Kind k) {
        switch (k) {
        case Kind::lt: return Kind::ge;
        case Kind::ge: return Kind::lt;
        case Kind::gt: return Kind::le;
        case Kind::le: return Kind::gt;
        case Kind::eq: return Kind::ne;
        default: return Kind::eq;
        }
    }
    struct Written {
        Place to;
        Operation *by;
        Value what;
    };
    Operation *root;
    llvm::SmallVector<Written> stores;
    // Tries counted: a step from what is kept, that is kept again.
    static Operation *stepOf(Value v) {
        Operation *d = uncast(v).getDefiningOp();
        return isa_and_nonnull<cir::AddOp, cir::SubOp, cir::IncOp, cir::DecOp, cir::PtrStrideOp>(d) ? d : nullptr;
    }
    static bool same(const Place &a, const Place &b) { return a.base == b.base && a.path == b.path; }
    // Which way tries are counted: 1 up, -1 down, 0 not seen to. Set back,
    // the count is so in a branch.
    int tried(Value v) {
        Value kept = v;
        if (Operation *step = stepOf(v)) kept = uncast(step->getOperand(0));
        auto ld = kept.getDefiningOp<cir::LoadOp>();
        if (!ld) return 0;
        const Place p = placeOf(ld.getAddr());
        int way = 0;
        for (const Written &w : stores) {
            if (!same(w.to, p)) continue;
            Operation *step = stepOf(w.what);
            auto was = step ? uncast(step->getOperand(0)).getDefiningOp<cir::LoadOp>() : cir::LoadOp();
            if (!was || !same(placeOf(was.getAddr()), p)) {
                if (!w.by->getParentOfType<cir::IfOp>() || w.by->getParentOp() == root) return 0;
                continue;
            }
            const auto n = step->getNumOperands() > 1 ? number(step->getOperand(1)) : std::optional<int64_t>(1);
            if (!n || *n == 0) return 0;
            const int goes = (isa<cir::SubOp, cir::DecOp>(step) ? -1 : 1) * (*n < 0 ? -1 : 1);
            if (way && way != goes) return 0;
            way = goes;
        }
        return way;
    }
    static std::optional<int64_t> number(Value v) {
        auto k = uncast(v).getDefiningOp<cir::ConstantOp>();
        auto n = k ? dyn_cast<cir::IntAttr>(k.getValue()) : cir::IntAttr();
        if (!n || n.getValue().getSignificantBits() > 62) return std::nullopt;
        return n.getValue().getSExtValue();
    }
    static constexpr int64_t kFew = 1 << 20;
    static bool few(Value v) {
        const auto n = number(v);
        return n && *n <= kFew && *n >= -kFew;
    }

    // Stays the same while the loop goes round.
    bool fixed(Value v) {
        v = uncast(v);
        Operation *d = v.getDefiningOp();
        if (!d || isa<cir::ConstantOp>(d) || !root->isProperAncestor(d)) return true;
        auto ld = dyn_cast<cir::LoadOp>(d);
        auto of = ld ? ld.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
        return of && llvm::all_of(of->getUsers(), [&](Operation *u) {
            return isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u) ||
                   (isa<cir::StoreOp>(u) && u->getOperand(0) != of.getResult() && !root->isProperAncestor(u));
        });
    }
    // Which way a variable goes that nothing else can reach, stepped once in
    // every round by what stays the same: 1 up, -1 down, 0 not seen to.
    int steps(cir::AllocaOp slot, bool &byOne) {
        cir::StoreOp step;
        for (Operation *u : slot->getUsers()) {
            if (isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) continue;
            auto st = dyn_cast<cir::StoreOp>(u);
            if (!st || st.getValue() == slot.getResult()) return 0;
            if (!root->isProperAncestor(st)) continue;
            if (step) return 0;
            step = st;
        }
        Operation *by = step ? stepOf(step.getValue()) : nullptr;
        if (!by) return 0;
        // A narrow one goes round before it gets there.
        if (auto n = dyn_cast<cir::IntType>(slot.getAllocaType()); n && n.getWidth() < 32) return 0;
        auto was = uncast(by->getOperand(0)).getDefiningOp<cir::LoadOp>();
        if (!was || was.getAddr() != slot.getResult() || (by->getNumOperands() > 1 && !fixed(by->getOperand(1)))) return 0;
        for (Operation *p = step; p->getParentOp() != root; p = p->getParentOp())
            if (!isa<cir::ScopeOp, cir::CleanupScopeOp>(p->getParentOp())) return 0;
        if (auto f = dyn_cast<cir::ForOp>(root); !f || !f.getStep().isAncestor(step->getParentRegion())) {
            bool skips = false;
            root->walk([&](cir::ContinueOp) { skips = true; });
            if (skips) return 0;
        }
        const auto n = by->getNumOperands() > 1 ? number(by->getOperand(1)) : std::optional<int64_t>(1);
        if (n && *n == 0) return 0;
        byOne = n && (*n == 1 || *n == -1);
        const int way = isa<cir::SubOp, cir::DecOp>(by) ? -1 : 1;
        return n && *n < 0 ? -way : way;
    }
    // Whether it cannot stay `on` for ever.
    bool counted(Value v, bool on) {
        Operation *d = v.getDefiningOp();
        if (!d || !root->isProperAncestor(d)) return false;
        if (auto j = junction(v))
            return j->both == on ? counted(j->a, on) || counted(j->b, on) : counted(j->a, on) && counted(j->b, on);
        if (isa<cir::NotOp>(d)) return counted(d->getOperand(0), !on);
        auto way = [&](Value v, bool &byOne) {
            v = uncast(v);
            if (Operation *step = stepOf(v)) {  // ++n < 9
                const bool kept = llvm::any_of(stores, [&](const Written &w) { return w.what && uncast(w.what) == v; });
                v = kept ? uncast(step->getOperand(0)) : Value();
            }
            auto ld = v ? v.getDefiningOp<cir::LoadOp>() : cir::LoadOp();
            auto slot = ld ? ld.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
            return slot ? steps(slot, byOne) : 0;
        };
        bool byOne = false;
        if (auto c = dyn_cast<cir::CmpOp>(d)) {
            using K = cir::CmpOpKind;
            K kind = c.getKind();
            Value end = c.getRhs();
            int goes = way(c.getLhs(), byOne);
            if (!goes) {
                goes = way(c.getRhs(), byOne), end = c.getLhs();
                kind = mirrored(kind);
            }
            if (!on) kind = contrary(kind);
            if (!goes || !fixed(end)) return false;
            if (uncast(end).getDefiningOp<cir::ConstantOp>() && isa<cir::IntType>(end.getType()) && !few(end)) return false;
            if (kind == K::lt || kind == K::le) return goes > 0;
            // Never below nought, where there is no sign.
            if (kind == K::ge && number(end) == 0) return false;
            if (kind == K::gt || kind == K::ge) return goes < 0;
            return kind == K::ne && byOne;
        }
        if (auto c = dyn_cast<cir::CastOp>(d)) {
            // while (--n)
            if (on && isa<cir::BoolType>(c.getType()) && !isa<cir::BoolType>(c.getSrc().getType()) &&
                way(c.getSrc(), byOne) < 0)
                return byOne;
            return counted(c.getSrc(), on);
        }
        return isa<cir::ExpectOp>(d) && counted(d->getOperand(0), on);
    }
};

}  // namespace

bool WaitLoops::ends(Operation *loop) { return LoopEnds(loop).sure(); }

// Whether a function reads an atomic or a volatile, or takes a lock. What the
// library does inside with its own is not that.
bool WaitLoops::asksOthers(cir::FuncOp g) {
    if (takesLock(g)) return true;
    if (g.getBody().empty()) return false;
    const std::string in = nameOf(g.getSymName()).context;
    const bool system = isSystemFunction(g);
    if (system && (StringRef(in).starts_with("std::atomic") || StringRef(in).starts_with("std::__atomic"))) return true;
    auto [it, fresh] = asksMemo.try_emplace(g, false);
    if (!fresh) return it->second;
    bool any = false;
    g.walk([&](Operation *op) {
        if (any) return;
        if (auto c = dyn_cast<cir::CallOp>(op))
            any = asksOthers(c);
        else if (auto ld = dyn_cast<cir::LoadOp>(op); ld && !system)
            any = ld.getMemOrder() || ld.getIsVolatile();
    });
    return asksMemo[g] = any;
}
bool WaitLoops::asksOthers(cir::CallOp c) {
    if (cir::FuncOp g = lookupCallee(c); g && takesLock(g)) return true;
    return llvm::any_of(pf.targets(c), [&](cir::FuncOp g) { return asksOthers(g); });
}

bool WaitLoops::hears(Operation *root) {
    bool any = false;
    root->walk([&](Operation *op) {
        if (any) return;
        if (auto ld = dyn_cast<cir::LoadOp>(op)) any = ld.getMemOrder() || ld.getIsVolatile();
        else if (op->getName().getStringRef().starts_with("cir.atomic") || isa<cir::InlineAsmOp>(op)) any = true;
        auto c = dyn_cast<cir::CallOp>(op);
        if (!c) return;
        const auto to = pf.targets(c);
        cir::FuncOp g = lookupCallee(c);
        any = takesLock(g) || (to.empty() && !(g && touchesOnlyItsArguments(g))) || llvm::any_of(to, [&](cir::FuncOp t) {
                  auto [it, fresh] = hearsMemo.try_emplace(t, false);
                  if (!fresh) return it->second;
                  const bool h = hears(t);
                  return hearsMemo[t] = h;
              });
    });
    return any;
}

bool WaitLoops::waits(Operation *loop) {
    llvm::SmallVector<Value> todo;
    llvm::DenseSet<Operation *> seen;
    loop->walk([&](Operation *op) {
        if (auto c = dyn_cast<cir::ConditionOp>(op); c && c->getParentOp() == loop) todo.push_back(c.getCondition());
        if (!isa<cir::BreakOp, cir::ReturnOp>(op)) return;
        for (Operation *p = op->getParentOp(); p != loop; p = p->getParentOp()) {
            if (isa<cir::BreakOp>(op) && (isLoop(p) || isa<cir::SwitchOp>(p))) break;
            if (auto i = dyn_cast<cir::IfOp>(p)) todo.push_back(i.getCondition());
        }
    });
    while (!todo.empty()) {
        Operation *d = todo.pop_back_val().getDefiningOp();
        if (!d || !loop->isProperAncestor(d) || !seen.insert(d).second) continue;
        if (auto ld = dyn_cast<cir::LoadOp>(d)) {
            if (ld.getMemOrder() || ld.getIsVolatile()) return true;
            // What the loop keeps in a variable.
            if (auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>())
                for (Operation *u : slot->getUsers())
                    if (auto st = dyn_cast<cir::StoreOp>(u); st && st.getAddr() == slot.getResult()) todo.push_back(st.getValue());
        }
        if (auto c = dyn_cast<cir::CallOp>(d)) {
            // Tried until it goes through: that brings an atomic up to date,
            // or takes a lock written by hand, which cannot be told apart.
            cir::FuncOp g = lookupCallee(c);
            if (g && StringRef(nameOf(g.getSymName()).base).starts_with("compare_exchange")) continue;
            if (asksOthers(c)) return true;
        }
        d->walk([&](cir::YieldOp y) { llvm::append_range(todo, y->getOperands()); });
        llvm::append_range(todo, d->getOperands());
    }
    return false;
}

// Whether the consumer yields or sleeps here.
bool WaitLoops::rests(Operation *op) {
    if (auto c = dyn_cast<cir::CallOp>(op)) {
        if (cir::FuncOp g = lookupCallee(c); g && g.getBody().empty() && handsBack(g.getSymName())) return true;
        return llvm::any_of(pf.targets(c), [&](cir::FuncOp g) {
            auto [it, fresh] = restsMemo.try_emplace(g, false);
            if (!fresh) return it->second;
            const bool r = rests(g);
            return restsMemo[g] = r;
        });
    }
    bool any = false;
    op->walk([&](cir::CallOp c) { any = any || rests(c); });
    return any;
}

// Whether the consumer comes to yield or sleep where it goes round here,
// each time or after some tries.
bool WaitLoops::comesToRest(Operation *root) {
    LoopEnds in(root);
    // The branches it is in are taken, or left (`past`), in the end.
    auto taken = [&](Operation *op, bool past) {
        for (Operation *p = op; p->getParentOp() != root; p = p->getParentOp()) {
            auto i = dyn_cast<cir::IfOp>(p->getParentOp());
            if (i) {
                const bool comes = in.comes(i.getCondition(), i.getThenRegion().isAncestor(p->getParentRegion()) != past);
                if (comes == past) return past;
                continue;
            }
            if (!past && !isa<cir::ScopeOp, cir::CleanupScopeOp>(p->getParentOp())) return false;
        }
        return !past;
    };
    bool any = false, passed = false;
    root->walk<WalkOrder::PreOrder>([&](Operation *op) {
        if (any || passed) return;
        bool leaves = isa<cir::GotoOp>(op) || (isa<cir::ReturnOp>(op) && op->getParentOp() != root);
        if (isa<cir::ContinueOp>(op)) {
            Operation *of = op->getParentOp();
            while (!isLoop(of)) of = of->getParentOp();
            leaves = of == root;
        }
        if (leaves && op->getParentRegion()->getParentOp() != root) passed = !taken(op, true);
        auto c = dyn_cast<cir::CallOp>(op);
        if (!c || !taken(c, false)) return;
        if (cir::FuncOp g = lookupCallee(c); g && g.getBody().empty()) {
            any = handsBack(g.getSymName());
            return;
        }
        const auto to = pf.targets(c);
        any = !to.empty() && llvm::all_of(to, [&](cir::FuncOp g) {
            auto [it, fresh] = comesToRestMemo.try_emplace(g, false);
            if (!fresh) return it->second;
            const bool r = comesToRest(g);
            return comesToRestMemo[g] = r;
        });
    });
    return any;
}

}  // namespace mlir::wtc
