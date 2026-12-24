#include "WTC/Transforms/FusionReport.h"

#include "WTC/Transforms/Blocking.h"
#include "WTC/Transforms/Utils.h"

#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Demangle/Demangle.h"

using namespace mlir;

namespace mlir::wtc {

namespace {

// What a thread asks or says of itself: merged, the answer is another's.
bool asksWhichThread(StringRef callee) {
    return llvm::StringSwitch<bool>(callee)
        .Cases({"pthread_self", "gettid", "sched_getcpu", "getcpu"}, true)
        .Cases({"pthread_setaffinity_np", "pthread_getaffinity_np", "sched_setaffinity", "sched_getaffinity"}, true)
        .Cases({"pthread_setschedparam", "pthread_setschedprio", "sched_setscheduler", "setpriority", "nice"}, true)
        .Cases({"pthread_setname_np", "prctl", "pthread_sigmask", "sigprocmask", "fesetround", "fesetenv"}, true)
        .Default(false);
}

struct Item {
    bool stop;
    std::string what;
    llvm::SmallVector<std::pair<Location, std::string>, 4> notes;
};

class Report {
public:
    Report(ModuleOp module, llvm::ArrayRef<FusionQueue> queues, size_t i, PathFields &fields)
        : module(module), queues(queues), q(queues[i]), pf(fields) {}
    void run();

private:
    ModuleOp module;
    llvm::ArrayRef<FusionQueue> queues;
    const FusionQueue &q;
    PathFields &pf;
    llvm::SmallVector<Item> items;
    // The consumer's work: the outermost loop on its thread that the pop is
    // in, or, without one, its thread's function; and all it may call.
    llvm::SmallVector<Operation *> loops;
    llvm::DenseSet<Operation *> work;
    llvm::StringSet<> queueClasses;

    Item &add(bool stop, std::string what) {
        items.push_back({stop, std::move(what), {}});
        return items.back();
    }
    bool ofQueue(cir::FuncOp f) const {
        const std::string n = plainName(f);
        return llvm::any_of(queueClasses.keys(), [&](StringRef c) { return StringRef(n).starts_with((c + "::").str()); });
    }
    static Operation *loopOf(const FusionAccess &a);
    // The functions an access is reached through on its thread, the one it
    // is in first.
    static llvm::SmallVector<cir::FuncOp> through(const FusionAccess &a) {
        llvm::SmallVector<cir::FuncOp> fs;
        for (Operation *op : a.chain) fs.push_back(op->getParentOfType<cir::FuncOp>());
        return fs;
    }
    // All the consumer's thread may run: what the functions the pops are
    // reached through call too, for a call through a pointer to a member
    // function is not followed (PathFields.h).
    llvm::DenseSet<Operation *> consumers() const {
        llvm::DenseSet<Operation *> all;
        for (const FusionAccess &a : q.pops) {
            for (Operation *f : pf.from(a.entry)) all.insert(f);
            for (cir::FuncOp f : through(a))
                for (Operation *g : pf.from(f)) all.insert(g);
        }
        return all;
    }
    // Its thread, by the first function of the program's own it runs.
    std::string threadOf(const FusionAccess &a) const {
        const auto fs = through(a);
        for (cir::FuncOp f : llvm::reverse(fs))
            if (const std::string n = plainName(f); !isSystemFunction(f) && !StringRef(n).contains(" std::") &&
                                                    !StringRef(n).starts_with("std::"))
                return n;
        return pf.entryName(cir::FuncOp(a.entry));
    }
    void inWork(llvm::function_ref<void(Operation *)> fn);
    void findWork();
    void threads();
    void feeders();
    void waits();
    void thirdThreads();
    void identity();
    void ends();
    void idles();
    void outside();
    void clocks();
    bool tellsOfPop(Value v, bool &negated) const;
};

Operation *Report::loopOf(const FusionAccess &a) {
    Operation *loop = nullptr;
    for (Operation *op : a.chain)
        for (Operation *p = op->getParentOp(); p && !isa<cir::FuncOp>(p); p = p->getParentOp())
            if (isa<cir::WhileOp, cir::DoWhileOp, cir::ForOp>(p)) loop = p;
    return loop;
}

void Report::inWork(llvm::function_ref<void(Operation *)> fn) {
    for (Operation *l : loops) l->walk(fn);
    // In the module's order: the report must not depend on addresses.
    for (cir::FuncOp f : pf.live)
        if (work.contains(f)) f->walk(fn);
}

void Report::findWork() {
    // What a queue does inside is its own affair, this one's and the others'.
    for (const FusionQueue &o : queues)
        for (auto *side : {&o.pushes, &o.pops})
            for (const FusionAccess &a : *side)
                if (auto call = dyn_cast<cir::CallOp>(a.op))
                    if (cir::FuncOp f = lookupCallee(call)) {
                        const std::string n = plainName(f);
                        const size_t p = n.rfind("::");
                        if (p != std::string::npos) queueClasses.insert(StringRef(n).take_front(p));
                    }
    for (const FusionAccess &a : q.pops) {
        Operation *l = loopOf(a);
        if (!l) l = a.chain.back()->getParentOfType<cir::FuncOp>();
        if (!llvm::is_contained(loops, l)) loops.push_back(l);
    }
    llvm::SmallVector<Operation *> todo;
    auto enter = [&](cir::CallOp call) {
        for (cir::FuncOp g : pf.targets(call))
            if (!ofQueue(g) && work.insert(g).second) todo.push_back(g);
    };
    for (Operation *l : loops) l->walk(enter);
    while (!todo.empty()) todo.pop_back_val()->walk(enter);
}

// One thread on each side, or the order of what arrives would change.
void Report::threads() {
    if (!q.known) {
        add(false, "how many threads push and pop is not known: more than one on a side would be in the way");
        return;
    }
    for (auto [n, side, what] : {std::tuple{q.producers, &q.pushes, "push"}, std::tuple{q.consumers, &q.pops, "pop"}}) {
        if (n < 2) continue;
        llvm::DenseSet<unsigned> seen, certain;
        for (const FusionAccess &a : *side)
            if (a.certain) certain.insert(a.thread);
        const bool sure = !q.several && certain.size() > 1;
        Item &it = add(sure, sure        ? std::string("several threads ") + what
                             : q.several ? std::string("several queues are made here and counted as one, and several "
                                                       "threads ") + what + "; for each queue it must be one"
                                         : std::string("several threads may ") + what + "; it must be one");
        for (const FusionAccess &a : *side)
            if (seen.insert(a.thread).second && it.notes.size() < 4)
                it.notes.push_back({a.op->getLoc(), std::string(what) + " on the thread of " + threadOf(a)});
    }
    for (const FusionAccess &a : q.pushes)
        if (auto f = a.op->getParentOfType<cir::FuncOp>(); f && work.contains(f)) {
            add(true, "the consumer's work may push to this queue again")
                .notes.push_back({a.op->getLoc(), "pushed here"});
            break;
        }
}

// What else the two threads are the consumers of. The producer slows down by
// what the consumer does; where it is itself
// the consumer of a queue that others push to without looking whether there
// was room, elements are lost that were not before.
void Report::feeders() {
    llvm::DenseSet<unsigned> mine;
    for (const FusionAccess &a : q.pushes) mine.insert(a.thread);
    llvm::DenseSet<unsigned> eats;
    for (const FusionAccess &a : q.pops) eats.insert(a.thread);
    for (const FusionQueue &o : queues) {
        if (&o == &q) continue;
        // The consumer may have more to do than this queue. Called at a push
        // here, it leaves the others waiting for the next one, unless it is
        // the only one to push to them.
        const bool fedElsewhere = llvm::any_of(o.pushes, [&](const FusionAccess &a) { return !eats.contains(a.thread); });
        for (const FusionAccess &a : o.pops)
            if (fedElsewhere && eats.contains(a.thread) && !mine.contains(a.thread)) {
                add(true, "the consumer's thread also empties queue " + o.label + ", which would wait for the next push here")
                    .notes.push_back({a.op->getLoc(), "taken here"});
                break;
            }
        const FusionAccess *pop = nullptr;
        for (const FusionAccess &a : o.pops)
            if (mine.contains(a.thread)) pop = &a;
        if (!pop) continue;
        llvm::SmallVector<const FusionAccess *> dropped, unseen;
        for (const FusionAccess &a : o.pushes) {
            auto call = dyn_cast<cir::CallOp>(a.op);
            if (!call) continue;  // wtc's own queue grows, or the push waits
            if (call.getNumResults() == 0) unseen.push_back(&a);
            else if (call->use_empty()) dropped.push_back(&a);
        }
        if (dropped.empty() && unseen.empty()) continue;
        Item &it = add(!dropped.empty(), "the producer's thread also empties queue " + o.label +
                                             (dropped.empty() ? ", and what its pushes do when it is full is not seen here"
                                                              : ", whose pushes do not look whether there was room: "
                                                                "a slower consumer there loses more elements"));
        llvm::SetVector<Operation *> at;
        for (const FusionAccess *a : dropped.empty() ? unseen : dropped) at.insert(a->op);
        for (Operation *op : at)
            if (it.notes.size() < 4) it.notes.push_back({op->getLoc(), "pushed here"});
    }
}

void Report::waits() {
    BlockingQuery query(module, {BlockingKind::Allocates, BlockingKind::Throws, BlockingKind::MayThrow});
    std::map<std::string, Item> byKind;
    for (Operation *l : loops)
        l->walk([&](cir::CallOp call) {
            cir::FuncOp f = lookupCallee(call);
            if (f && ofQueue(f)) return;
            auto s = query.at(call);
            if (!s) return;
            // The clock, and the library's own throwing.
            if (s->callee) {
                const StringRef n = s->callee.getSymName();
                if (n.starts_with("_ZSt") && n.contains("__throw_")) return;
                if (n.starts_with("_ZNSt6chrono")) return;
            }
            std::string what;
            switch (s->kind) {
            case BlockingKind::Waits:
            case BlockingKind::Threading: what = "the consumer may wait for another thread"; break;
            case BlockingKind::Sleeps: what = "the consumer sleeps"; break;
            case BlockingKind::InputOutput: what = "the consumer does input or output"; break;
            default: what = "the consumer calls code that is not read here"; break;
            }
            Item &it = byKind[what];
            it.what = what;
            if (it.notes.size() < 3) it.notes.push_back({s->leaf->getLoc(), s->why});
        });
    for (auto &[k, it] : byKind) items.push_back({false, it.what, it.notes});
    // An end that is not a count: a loop that never ends would now stop the
    // producer too.
    unsigned open = 0;
    Operation *first = nullptr;
    llvm::DenseSet<Operation *> seen;
    inWork([&](Operation *op) {
        if (!isa<cir::WhileOp, cir::DoWhileOp, cir::ForOp>(op) || llvm::is_contained(loops, op)) return;
        auto f = op->getParentOfType<cir::FuncOp>();
        if (isSystemFunction(f) || !seen.insert(op).second) return;
        // The loops around the pop go with the queue.
        for (const FusionAccess &a : q.pops)
            for (Operation *c : a.chain)
                if (op->isProperAncestor(c)) return;
        if (auto l = dyn_cast<cir::ForOp>(op); l && !loopTrips(l).isUnbounded()) return;
        ++open;
        if (!first) first = op;
    });
    if (open)
        add(false, std::to_string(open) + (open == 1 ? " loop in the consumer's work has" : " loops in the consumer's work have") +
                       " no fixed count: one that did not end would stop the producer too")
            .notes.push_back({first->getLoc(), open == 1 ? "here" : "the first is here"});
}

void Report::thirdThreads() {
    // The two threads' own entry points. One whose function several entry
    // points reach stands for all of them but itself.
    llvm::DenseSet<Operation *> ours;
    const auto entries = pf.entries();
    for (auto *side : {&q.pushes, &q.pops})
        for (const FusionAccess &a : *side) {
            // What a pointer to a member function calls is an entry point
            // of its own (WTCPathReport.cpp), so several may be passed.
            Operation *entry = cir::FuncOp(a.entry);
            for (cir::FuncOp f : through(a))
                if (f.getSymName() != "main" || f.getOperation() == entry)
                    if (llvm::is_contained(entries, f.getOperation())) ours.insert(f);
            if (llvm::is_contained(entries, entry)) {
                ours.insert(entry);
                continue;
            }
            llvm::SmallVector<Operation *> to;
            for (Operation *e : entries)
                if (pf.from(e).contains(entry)) to.push_back(e);
            if (to.size() == 1) ours.insert(to.front());
        }
    llvm::DenseMap<Operation *, Operation *> third;  // function -> an entry point it is reached from
    llvm::DenseSet<Operation *> onMain;
    for (Operation *e : entries) {
        if (ours.contains(e)) continue;
        const StringRef n = cast<cir::FuncOp>(e).getSymName();
        if (n.starts_with("_GLOBAL__")) continue;
        for (Operation *f : pf.from(e)) n == "main" ? (void)onMain.insert(f) : (void)third.try_emplace(f, e);
    }
    // Functions of the consumer's work, and the ones its loop is in.
    llvm::DenseSet<Operation *> here(work.begin(), work.end());
    for (Operation *l : loops)
        if (auto f = isa<cir::FuncOp>(l) ? cast<cir::FuncOp>(l) : l->getParentOfType<cir::FuncOp>()) here.insert(f);

    unsigned mainOnly = 0, kept = 0;
    // By class and by who else uses it: a histogram's five fields are one
    // thing to look at.
    struct Shared {
        llvm::SmallVector<std::string, 4> names;
        Operation *at, *other;
        bool writes = false;
    };
    llvm::MapVector<std::pair<StringRef, Operation *>, Shared> shared;
    unsigned n = 0;
    for (auto &[key, users] : pf.fields) {
        if (queueClasses.contains(key.first)) continue;
        PathFields::Access mine;
        for (auto &[f, a] : users)
            if (here.contains(f)) {
                mine.touch |= a.touch;
                if (!mine.first) mine.first = a.first;
                if (!mine.firstWrite) mine.firstWrite = a.firstWrite;
            }
        if (!(mine.touch & (PathFields::kRead | PathFields::kWrite))) continue;
        const bool writes = mine.touch & PathFields::kWrite;
        Operation *other = nullptr;
        bool byMain = false, isKept = false;
        for (auto &[f, a] : users) {
            isKept |= a.kept != nullptr;
            if (!(a.touch & PathFields::kWrite) && !(writes && (a.touch & PathFields::kRead))) continue;
            if (third.count(f) && !other) other = f;
            byMain |= onMain.contains(f);
        }
        if (!other) {
            mainOnly += byMain;
            kept += !byMain && isKept;
            continue;
        }
        ++n;
        Operation *at = mine.firstWrite ? mine.firstWrite : mine.first;
        auto [it, fresh] = shared.insert({{key.first.empty() ? StringRef(key.second) : StringRef(key.first), third[other]},
                                          {{}, at, other, writes}});
        it->second.names.push_back(key.first.empty() ? "" : key.second);
        if (writes && !it->second.writes) it->second.at = at, it->second.writes = true;
    }
    if (n) {
        Item &it = add(false, "a third thread's code uses " + std::to_string(n) + (n == 1 ? " field" : " fields") +
                                  " the consumer's work does; what it sees may rest on there being two threads");
        for (auto &[k, v] : shared) {
            if (it.notes.size() == 16) {
                it.notes.push_back({q.at->getLoc(), "and " + std::to_string(shared.size() - 16) + " more classes"});
                break;
            }
            std::string what = k.first.str();
            if (v.names.size() == 1 && !v.names[0].empty()) what += "::" + v.names[0];
            else if (v.names.size() > 1)
                what += ": " + llvm::join(llvm::ArrayRef(v.names).take_front(4), ", ") + (v.names.size() > 4 ? ", ..." : "");
            it.notes.push_back({v.at->getLoc(), what + (v.writes ? ", written here, used by " : ", read here, written by ") +
                                                    plainName(cast<cir::FuncOp>(v.other)) + " on the thread of " +
                                                    pf.entryName(k.second)});
        }
    }
    if (mainOnly)
        add(false, std::to_string(mainOnly) + (mainOnly == 1 ? " field" : " fields") +
                       " of the consumer's work main's code uses too, before, after or in between");
    if (kept)
        add(false, std::to_string(kept) + (kept == 1 ? " field" : " fields") +
                       " of the consumer's work have their address kept somewhere, and may be used where they are not named");
}

void Report::identity() {
    const llvm::DenseSet<Operation *> all = consumers();
    Item it{false, "the consumer's thread asks or says which thread it is", {}};
    for (cir::FuncOp f : pf.live) {
        if (!all.contains(f)) continue;
        f.walk([&](Operation *op) {
            std::string what;
            if (auto call = dyn_cast<cir::CallOp>(op)) {
                cir::FuncOp g = lookupCallee(call);
                if (g && g.getBody().empty() && asksWhichThread(g.getSymName())) what = "calls " + g.getSymName().str();
            } else if (auto gg = dyn_cast<cir::GetGlobalOp>(op); gg && gg.getTls()) {
                const std::string n = llvm::demangle(gg.getName().str());
                if (!isReservedName(n)) what = "names the thread-local " + n;
            }
            if (!what.empty() && it.notes.size() < 4) it.notes.push_back({op->getLoc(), what});
        });
    }
    if (!it.notes.empty()) items.push_back(it);
}

// What ends the consumer's loop. Merged, nobody asks any more: whoever
// stopped the consumer that way must stop it some other.
void Report::ends() {
    llvm::SetVector<Operation *> takes;
    for (const FusionAccess &a : q.pops) takes.insert(a.op);
    if (takes.size() > 1) {
        Item &it = add(false, "the consumer takes elements in " + std::to_string(takes.size()) +
                                  " places, so what it does with one may wait for the next");
        for (Operation *op : takes)
            if (it.notes.size() < 4) it.notes.push_back({op->getLoc(), "taken here"});
    }
    for (Operation *l : loops) {
        Item leaves{false, "the consumer may stop for good while the producer goes on", {}};
        l->walk([&](Operation *op) {
            if (!isa<cir::BreakOp, cir::ReturnOp>(op) || isa<cir::FuncOp>(l)) return;
            Operation *of = op->getParentOp();
            while (of != l && !isa<cir::WhileOp, cir::DoWhileOp, cir::ForOp, cir::SwitchOp>(of)) of = of->getParentOp();
            if ((of == l || isa<cir::ReturnOp>(op)) && leaves.notes.size() < 4)
                leaves.notes.push_back({op->getLoc(), "leaves its loop here"});
        });
        if (!leaves.notes.empty()) items.push_back(leaves);
        if (isa<cir::FuncOp>(l)) continue;
        std::vector<std::string> names;
        auto ask = [&](std::string n) {
            if (!llvm::is_contained(names, n)) names.push_back(std::move(n));
        };
        Region *cond = isa<cir::WhileOp>(l)     ? &cast<cir::WhileOp>(l).getCond()
                       : isa<cir::DoWhileOp>(l) ? &cast<cir::DoWhileOp>(l).getCond()
                                                : &cast<cir::ForOp>(l).getCond();
        cond->walk([&](Operation *op) {
            if (auto call = dyn_cast<cir::CallOp>(op)) {
                cir::FuncOp f = lookupCallee(call);
                if (f && !ofQueue(f) && !isSystemFunction(f)) ask(plainName(f));
            } else if (auto gg = dyn_cast<cir::GetGlobalOp>(op)) {
                {
                std::string n = llvm::demangle(gg.getName().str());
                if (!isReservedName(n)) ask(std::move(n));
            }
            } else if (auto gm = dyn_cast<cir::GetMemberOp>(op)) {
                auto r = dyn_cast<cir::RecordType>(cast<cir::PointerType>(gm.getAddr().getType()).getPointee());
                if (r && r.getName() && !isReservedName(r.getName().getValue()))
                    ask(r.getName().getValue().str() + "::" + gm.getName().str());
            }
        });
        if (names.empty()) continue;
        add(false, "the consumer's loop goes on while " + llvm::join(names, ", ") +
                       " says so, which nothing would ask any more: is what is left in the queue then handled, and is "
                       "anything freed that the producer would now use?")
            .notes.push_back({l->getLoc(), "the loop"});
    }
}

// Whether a condition says that the pop gave an element: its result, or the
// optional it returned asked.
bool Report::tellsOfPop(Value v, bool &negated) const {
    auto isPop = [&](Operation *op) { return op && llvm::any_of(q.pops, [&](const FusionAccess &a) { return a.op == op; }); };
    for (unsigned i = 0; i < 8; ++i) {
        Operation *op = v.getDefiningOp();
        if (!op) return false;
        if (isPop(op)) return true;
        if (isa<cir::NotOp>(op)) negated = !negated;
        if (isa<cir::NotOp, cir::CastOp>(op)) {
            v = op->getOperand(0);
            continue;
        }
        Value slot;
        if (auto ld = dyn_cast<cir::LoadOp>(op)) slot = ld.getAddr();
        else if (isa<cir::CallOp>(op) && op->getNumOperands()) slot = traceToLocalRoot(op->getOperand(0));
        if (!slot || !slot.getDefiningOp<cir::AllocaOp>()) return false;
        for (Operation *u : slot.getUsers()) {
            if (isPop(u)) return true;
            if (auto st = dyn_cast<cir::StoreOp>(u); st && st.getAddr() == slot && isPop(st.getValue().getDefiningOp()))
                return true;
        }
        return false;
    }
    return false;
}

// What the consumer does without an element: when it finds the queue empty,
// or once per round of a loop outside the one that empties it. Merged, there
// is no such moment, and someone has to say when it is done.
void Report::idles() {
    Item it{false, "the consumer also works when it finds the queue empty; merged, it never does", {}};
    llvm::DenseSet<Operation *> seen;
    auto works = [&](Operation *op) {
        if (it.notes.size() >= 4 || !seen.insert(op).second) return;
        if (auto st = dyn_cast<cir::StoreOp>(op)) {
            if (!traceToLocalRoot(st.getAddr()).getDefiningOp<cir::AllocaOp>())
                it.notes.push_back({op->getLoc(), "writes here"});
            return;
        }
        auto call = dyn_cast<cir::CallOp>(op);
        if (!call) return;
        cir::FuncOp f = lookupCallee(call);
        if (f && (ofQueue(f) || isSystemFunction(f))) return;
        it.notes.push_back({op->getLoc(), f ? "calls " + plainName(f) : "calls through a pointer"});
    };
    for (const FusionAccess &a : q.pops) {
        Operation *outer = loopOf(a);
        if (!outer) continue;
        // The branches on what the pop said.
        outer->walk([&](cir::IfOp i) {
            bool negated = false;
            if (!tellsOfPop(i.getCondition(), negated)) return;
            Region &none = negated ? i.getThenRegion() : i.getElseRegion();
            none.walk(works);
        });
        // The rounds of an outer loop, but for the loop that empties.
        Operation *inner = nullptr;
        for (Operation *op : a.chain) {
            for (Operation *p = op->getParentOp(); p && p != outer && !isa<cir::FuncOp>(p) && !inner; p = p->getParentOp())
                if (isa<cir::WhileOp, cir::DoWhileOp, cir::ForOp>(p)) inner = p;
        }
        if (!inner) continue;
        // A wait for one element, while (!q.pop(v)) ;, empties nothing.
        bool handles = false;
        inner->walk([&](Operation *op) {
            if (auto call = dyn_cast<cir::CallOp>(op)) {
                cir::FuncOp f = lookupCallee(call);
                handles |= op != a.op && !(f && (ofQueue(f) || isSystemFunction(f)));
            }
        });
        if (!handles) continue;
        Region *cond = isa<cir::WhileOp>(outer) ? &cast<cir::WhileOp>(outer).getCond()
                       : isa<cir::ForOp>(outer) ? &cast<cir::ForOp>(outer).getCond()
                                                : &cast<cir::DoWhileOp>(outer).getCond();
        outer->walk<WalkOrder::PreOrder>([&](Operation *op) {
            if (op == inner || (op->getParentRegion() && cond->isAncestor(op->getParentRegion()))) return WalkResult::skip();
            works(op);
            return WalkResult::advance();
        });
    }
    if (!it.notes.empty()) items.push_back(it);
}

// A producer that waits for the outside, a socket or a clock, is late by
// what the consumer does.
void Report::outside() {
    BlockingQuery query(module, {BlockingKind::Allocates, BlockingKind::Throws, BlockingKind::MayThrow,
                                 BlockingKind::Opaque, BlockingKind::UnknownTarget, BlockingKind::Assembly,
                                 BlockingKind::NotRead});
    Item it{false, "the producer waits for something outside the queue, and would come back to it later", {}};
    llvm::SetVector<Operation *> from;
    for (const FusionAccess &a : q.pushes)
        if (Operation *l = loopOf(a)) from.insert(l);
    for (Operation *l : from)
        l->walk([&](cir::CallOp call) {
            cir::FuncOp f = lookupCallee(call);
            if (it.notes.size() >= 3 || (f && ofQueue(f))) return;
            auto s = query.at(call);
            if (!s || StringRef(s->why).contains("static-initialisation")) return;
            // Output waits for nobody it could miss.
            const StringRef n = s->callee ? s->callee.getSymName() : StringRef();
            if (n.contains("ostream") || n.contains("print") || n.contains("write") || n.contains("send") || n.contains("put"))
                return;
            it.notes.push_back({s->leaf->getLoc(), s->why});
        });
    if (!it.notes.empty()) items.push_back(it);
}

// A time taken before the push and read by the consumer has the crossing in
// it, and what it waited in the queue. Merged, it has neither, and says how
// long a call takes.
void Report::clocks() {
    Item it{false, "the consumer reads the clock: a time that included the crossing no longer would", {}};
    inWork([&](Operation *op) {
        auto call = dyn_cast<cir::CallOp>(op);
        cir::FuncOp f = call ? lookupCallee(call) : cir::FuncOp();
        if (!f || !f.getBody().empty() || !it.notes.empty()) return;
        const StringRef n = f.getSymName();
        if (n == "clock_gettime" || n == "gettimeofday" || (n.starts_with("_ZNSt6chrono") && n.ends_with("3nowEv")))
            it.notes.push_back({op->getLoc(), "read here"});
    });
    if (!it.notes.empty()) items.push_back(it);
}

void Report::run() {
    if (q.pushes.empty() || q.pops.empty()) return;
    findWork();
    threads();
    feeders();
    waits();
    thirdThreads();
    identity();
    ends();
    idles();
    outside();
    clocks();
    const unsigned stops = llvm::count_if(items, [](const Item &i) { return i.stop; });
    InFlightDiagnostic d = q.at->emitRemark();
    d << "wtc: fusion: queue " << q.label << ": running " << threadOf(q.pops.front())
                                << (q.producers < 2 ? " on the thread of " + threadOf(q.pushes.front())
                                                                       : std::string(" on its producers' threads"))
                                << ": ";
    if (stops) d << stops << (stops == 1 ? " thing is" : " things are") << " in the way, ";
    else d << "nothing found in the way, ";
    d << items.size() - stops << " to look at";
    d.report();  // ahead of what it counts
    llvm::stable_sort(items, [](const Item &a, const Item &b) { return a.stop > b.stop; });
    for (const Item &i : items) {
        auto r = q.at->emitRemark() << "wtc: fusion: " << (i.stop ? "in the way: " : "look at: ") << i.what;
        for (auto &[loc, n] : i.notes) r.attachNote(loc) << n;
    }
}

}  // namespace

void reportFusion(ModuleOp module, llvm::ArrayRef<FusionQueue> queues, size_t i, PathFields &fields) {
    Report(module, queues, i, fields).run();
}

}  // namespace mlir::wtc
