#include "WTC/Transforms/FusionReport.h"

#include "WTC/Transforms/Blocking.h"
#include "WTC/Transforms/CriticalSections.h"
#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/LiftNames.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/Transforms/WaitLoops.h"
#include "WTC/WTCOps.h"

#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Demangle/Demangle.h"

using namespace mlir;

namespace mlir::wtc {

// Back through casts, members and bases to a pointer to the queue's class.
static Value queueReachedBy(Value v, Type queue) {
    for (unsigned i = 0; i < 12 && v; ++i) {
        auto pt = dyn_cast<cir::PointerType>(v.getType());
        if (!pt) return {};
        if (pt.getPointee() == queue) return v;
        Operation *d = v.getDefiningOp();
        if (!isa_and_nonnull<cir::CastOp, cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp, cir::BaseClassAddrOp>(d))
            return {};
        v = d->getOperand(0);
    }
    return {};
}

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
    FusionAnswer run(bool fuse);

private:
    ModuleOp module;
    llvm::ArrayRef<FusionQueue> queues;
    const FusionQueue &q;
    PathFields &pf;
    llvm::SmallVector<Item> items;
    FusionAnswer answer;
    // The consumer's work: the outermost loop on its thread that the pop is
    // in, or, without one, its thread's function; and all it may call.
    llvm::SmallVector<Operation *> loops;
    llvm::DenseSet<Operation *> work;
    llvm::StringSet<> queueClasses;

    Item &add(bool stop, std::string what) {
        items.push_back({stop, std::move(what), {}});
        return items.back();
    }
    // The queue's own function, or one local to it; not that of a class
    // nested in it, a reader that holds the queue, say.
    bool ofQueue(cir::FuncOp f) const {
        const std::string context = nameOf(f.getSymName()).context;
        if (queueClasses.contains(context)) return true;
        return llvm::any_of(queueClasses.keys(), [&](StringRef c) {
            StringRef rest(context);
            return !c.empty() && rest.consume_front(c) && rest.starts_with("::") && rest.contains('(');
        });
    }
    static Operation *loopOf(const FusionAccess &a);
    // The functions an access is reached through on its thread, the one it
    // is in first.
    static llvm::SmallVector<cir::FuncOp> through(const FusionAccess &a) {
        llvm::SmallVector<cir::FuncOp> fs;
        for (Operation *op : a.chain) fs.push_back(op->getParentOfType<cir::FuncOp>());
        return fs;
    }
    // The queues whose consumers may run within a push to this one: its own,
    // and those its consumer feeds in turn, where they are fused too.
    llvm::SmallVector<const FusionQueue *> onTop() const {
        llvm::SmallVector<const FusionQueue *> out{&q};
        for (size_t i = 0; i < out.size(); ++i)
            for (const FusionQueue &o : queues)
                if (o.fused && !llvm::is_contained(out, &o) && llvm::any_of(o.pushes, [&](const FusionAccess &p) {
                        return llvm::any_of(out[i]->pops, [&](const FusionAccess &a) { return a.thread == p.thread; });
                    }))
                    out.push_back(&o);
        return out;
    }
    // All the consumer's thread may run: what the functions the pops are
    // reached through call too, for a call through a pointer to a member
    // function is not followed (PathFields.h).
    llvm::DenseSet<Operation *> consumers() const { return consumers(q); }
    llvm::DenseSet<Operation *> consumers(const FusionQueue &of) const {
        llvm::DenseSet<Operation *> all;
        for (const FusionAccess &a : of.pops) {
            for (Operation *f : pf.from(a.entry)) all.insert(f);
            for (cir::FuncOp f : through(a))
                for (Operation *g : pf.from(f)) all.insert(g);
        }
        // A function whose address the consumer takes, a comparison for
        // qsort, a std::function's: it may be called from code not read here.
        llvm::SmallVector<Operation *> todo(all.begin(), all.end());
        while (!todo.empty())
            todo.pop_back_val()->walk([&](cir::GetGlobalOp gg) {
                auto g = throughAliases(module, symbolIn<cir::FuncOp>(module, gg.getName()));
                if (!g || g.getBody().empty() || all.contains(g)) return;
                for (Operation *h : pf.from(g))
                    if (all.insert(h).second) todo.push_back(h);
            });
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
    void looks();
    void refuse(std::string why, Operation *at) {
        if (answer.refused.empty()) answer.refused = std::move(why), answer.refusedAt = at;
    }
    void bound(const llvm::DenseSet<Operation *> &all);
    void waitingPop();
    // The points, and the consumer's functions that come to one.
    llvm::DenseSet<Operation *> points, reach;
    void findPoints(const llvm::DenseSet<Operation *> &all);
    void findRounds(const llvm::DenseSet<Operation *> &all);
    bool comesToQueue(Operation *op) {
        if (points.contains(op)) return true;
        auto c = dyn_cast<cir::CallOp>(op);
        return c && llvm::any_of(pf.targets(c), [&](cir::FuncOp g) { return reach.contains(g); });
    }
    WaitLoops waiting{pf};
    bool afterPoint(Operation *at, const llvm::DenseSet<Operation *> &all);
    void bareLoops(const llvm::DenseSet<Operation *> &all);
    void keptParts();
    void locks(const llvm::DenseSet<Operation *> &all);
    bool otherMutexes();
    std::optional<bool> others;
    bool plainLock(cir::CallOp c);
    std::optional<BlockingQuery> quiet;
    std::optional<BlockingSite> mayWait(Operation *op);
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
                        if (const std::string c = nameOf(f.getSymName()).context; !c.empty()) queueClasses.insert(c);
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
            case BlockingKind::Threading:
                what = "the consumer may wait for another thread";
                break;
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
        if (!goesRound(op) || llvm::is_contained(loops, op)) return;
        auto f = op->getParentOfType<cir::FuncOp>();
        if (isSystemFunction(f) || !seen.insert(op).second) return;
        // The loops around the pop go with the queue.
        for (const FusionAccess &a : q.pops)
            for (Operation *c : a.chain)
                if (op->isProperAncestor(c)) return;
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

FusionAnswer Report::run(bool fuse) {
    if (q.pushes.empty() || q.pops.empty()) return {};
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
    answer.inTheWay = stops;
    if (fuse) looks();
    return answer;
}

// Calls that leave or find something with the thread they are made on.
// errno is asked again after every switch (WTCFuse.cpp), and kept.
bool bindsToThread(StringRef callee) {
    if (callee.contains("at_thread_exit") || callee.contains("_M_set_delayed_result")) return true;
    return llvm::StringSwitch<bool>(callee)
        .Cases({"uselocale", "__cxa_thread_atexit", "__cxa_thread_atexit_impl", "__h_errno_location"}, true)
        .Cases({"dlerror", "sched_getcpu", "getcpu", "syscall"}, true)
        .Cases({"pthread_setspecific", "pthread_getspecific", "tss_set", "tss_get", "pthread_getattr_np"}, true)
        .Cases({"pthread_once", "__sigsetjmp", "sigsetjmp", "swapcontext", "setcontext", "makecontext"}, true)
        .Cases({"pthread_exit", "prctl", "nice", "raise", "getpriority", "setpriority", "sched_setscheduler", "sched_setparam"}, true)
        .Cases({"pthread_sigmask", "sigprocmask", "pthread_setcancelstate", "pthread_setcanceltype"}, true)
        .Default(false);
}

// Waits for another thread to say something, with no end of its own.
bool waitsForWord(StringRef callee) {
    return callee.starts_with("pthread_cond_") ? callee.contains("wait")
           : callee.starts_with("cnd_")        ? callee.contains("wait")
           : callee.starts_with("sem_")        ? callee.contains("wait")
           : callee.starts_with("_ZNSt18condition_variable") || callee.starts_with("_ZNSt3_V222condition_variable_any")
               ? callee.contains("wait")
               : callee == "pthread_barrier_wait" || callee == "sigwait" || callee == "sigwaitinfo" || callee == "pause" ||
                     callee == "sigsuspend";
}

// WTC's own runtime, which the consumer is not taken from (answer.guards).
static bool ofRuntime(cir::FuncOp f) {
    if (!f) return false;
    // A thread-local's wrapper is named after it.
    return StringRef(nameOf(f.getSymName()).context).starts_with("wtc::") || f.getSymName().starts_with("_ZTWN3wtc") ||
           f.getSymName().starts_with("_ZTHN3wtc");
}

void Report::bound(const llvm::DenseSet<Operation *> &all) {
    for (cir::FuncOp f : pf.live) {
        if (ofRuntime(f)) continue;
        const bool consumers = all.contains(f);
        f.walk([&](Operation *op) {
            auto call = dyn_cast<cir::CallOp>(op);
            cir::FuncOp g = call ? lookupCallee(call) : cir::FuncOp();
            const StringRef n = g && g.getBody().empty() ? g.getSymName() : StringRef();
            // Aimed at the consumer's thread, they miss it.
            if (n == "pthread_cancel" || n == "pthread_kill" || n == "tgkill")
                refuse("the program calls " + n.str() + ", which may be meant for the consumer, whichever thread runs it", op);
            if (!consumers) return;
            if (auto gg = dyn_cast<cir::GetGlobalOp>(op); gg && gg.getTls())
                refuse("its consumer names the thread-local variable " + llvm::demangle(gg.getName().str()), op);
            if (auto a = dyn_cast<cir::InlineAsmOp>(op); a && a.getAsmString().contains("%fs"))
                refuse("its consumer has assembly that asks which thread it is on", op);
            // Each thread's own; good until the other side asks for its.
            if (n == "__errno_location" || n == "strerror" || n == "strsignal" || n == "inet_ntoa")
                for (Operation *u : op->getUsers())
                    if (auto st = dyn_cast<cir::StoreOp>(u); st && !isSystemFunction(f) && st.getValue() == op->getResult(0))
                        refuse("its consumer keeps what " + n.str() + " returned, which is its thread's", op);
            if (n == "pthread_join" || n == "_ZNSt6thread4joinEv")
                refuse("its consumer joins a thread, its producer perhaps", op);
            if (bindsToThread(n))
                refuse("its consumer calls " + llvm::demangle(n.str()) + ", which is about the thread it is on", op);
            if (waitsForWord(n))
                refuse("its consumer waits in " + llvm::demangle(n.str()) + ", for its producer perhaps", op);
        });
    }
}

void Report::findPoints(const llvm::DenseSet<Operation *> &all) {
    points.insert(answer.looks.begin(), answer.looks.end());
    for (const FusionAccess &a : q.pops) points.insert(a.op);
    for (bool more = true; more;) {
        more = false;
        for (cir::FuncOp f : pf.live) {
            if (!all.contains(f) || reach.contains(f) || ofQueue(f)) continue;
            bool has = false;
            f.walk([&](Operation *op) { has |= comesToQueue(op); });
            if (has) more |= reach.insert(f).second;
        }
    }
}

// Whether the program ends right after, come what may: what an assertion says
// before exit().
static bool lastWords(Operation *op) {
    auto leaves = [](Operation *o) {
        return o->walk([](Operation *x) {
                     return isa<cir::ReturnOp, cir::GotoOp, cir::BreakOp, cir::ContinueOp, cir::ThrowOp>(x) ? WalkResult::interrupt() : WalkResult::advance();
                 }).wasInterrupted();
    };
    for (; op && !isa<cir::FuncOp>(op); op = op->getParentOp()) {
        if (leaves(op)) return false;
        for (Operation *o = op->getNextNode(); o && !leaves(o); o = o->getNextNode())
            if (auto c = dyn_cast<cir::CallOp>(o))
                if (cir::FuncOp g = lookupCallee(c); g && (g.getSymName() == "exit" || g.getSymName() == "abort")) return true;
    }
    return false;
}

// A loop that lets time pass, by the processor's clock or a pause: perhaps
// till what another thread writes to a plain variable is seen.
static bool passesTime(Operation *loop) {
    return loop->walk([](cir::LLVMIntrinsicCallOp in) {
                   const StringRef n = in.getIntrinsicName();
                   return n.contains("pause") || n.contains("rdtsc") || n.contains("fence") || n.contains("clflush") ? WalkResult::interrupt()
                                                                                                                       : WalkResult::advance();
               }).wasInterrupted();
}

// A pop that waits for an element would wait on the producer's thread.
void Report::waitingPop() {
    llvm::SmallVector<cir::CallOp> takes;
    for (const FusionAccess &a : q.pops)
        if (auto call = dyn_cast<cir::CallOp>(a.op)) takes.push_back(call);
    for (Operation *op : answer.looks)
        if (auto call = dyn_cast<cir::CallOp>(op)) takes.push_back(call);
    const std::string why = "what its consumer does to the queue has a loop in it, and may wait there for an element";
    for (cir::CallOp call : takes)
        for (cir::FuncOp g : pf.targets(call)) {
            llvm::SetVector<Operation *> fs;
            fs.insert(g);
            for (size_t i = 0; i < fs.size(); ++i)
                fs[i]->walk([&](cir::CallOp c) {
                    for (cir::FuncOp t : pf.targets(c))
                        if (!isSystemFunction(t) || !lastWords(c)) fs.insert(t);
                });
            for (Operation *f : fs) {
                if (!jumpsOnce(f)) refuse(why, f);
                f->walk([&](Operation *op) {
                    if (goesRound(op) && (waiting.hears(op) || passesTime(op)) && !WaitLoops::ends(op)) refuse(why, op);
                    auto c = dyn_cast<cir::CallOp>(op);
                    cir::FuncOp to = c ? lookupCallee(c) : cir::FuncOp();
                    if (!to) return;
                    if (to.getOperation() == f || pf.from(to).contains(f)) refuse(why, op);
                    if (!to.getBody().empty()) return;
                    const StringRef n = to.getSymName();
                    // The queue's own mutex, let go before it returns.
                    if (n.starts_with("pthread_mutex_") || n.starts_with("pthread_spin_")) return;
                    if (auto b = externalBlocking(to);
                        b && (b->kind == BlockingKind::Waits || b->kind == BlockingKind::Sleeps ||
                              b->kind == BlockingKind::InputOutput) &&
                        !(b->kind == BlockingKind::InputOutput && n != "read" && lastWords(op)))
                        refuse("what its consumer does to the queue may wait there: it " + b->what, op);
                });
            }
        }
    // It must say somehow that there is nothing. A wtc::queue's does.
    if (llvm::any_of(q.pops, [](const FusionAccess &a) { return isa<QueuePopOp>(a.op); })) return;
    for (cir::CallOp call : takes)
        if (fusionAsk(call, llvm::any_of(q.pops, [&](const FusionAccess &a) { return a.op == call.getOperation(); })).kind !=
            FusionAsk::Unsaid)
            return;
    refuse("neither its pop nor what else its consumer asks the queue says whether there is an element", q.pops.front().op);
}

// Whether the consumer may have come to the queue before it gets here. What
// is ahead of that always runs on its own thread (Fuse::live).
bool Report::afterPoint(Operation *at, const llvm::DenseSet<Operation *> &all) {
    auto comes = [&](Operation *op) {
        bool any = false;
        op->walk([&](Operation *o) { any |= comesToQueue(o); });
        return any;
    };
    llvm::SmallVector<Operation *> todo{at};
    llvm::DenseSet<Operation *> seen;
    while (!todo.empty()) {
        Operation *op = todo.pop_back_val();
        for (; !isa<cir::FuncOp>(op); op = op->getParentOp()) {
            if (op->getBlock() != &op->getParentRegion()->front()) return true;
            for (Operation *o = op->getPrevNode(); o; o = o->getPrevNode())
                if (comes(o)) return true;
            if (op != at && isLoop(op) && comes(op)) return true;
            // From a clean-up or a handler, what it belongs to is ahead.
            if (Operation *in = op->getParentOp(); !isa<cir::IfOp, cir::SwitchOp, cir::TernaryOp, cir::FuncOp>(in))
                for (Region &r : in->getRegions()) {
                    if (&r == op->getParentRegion()) break;
                    for (Block &b : r)
                        for (Operation &o : b)
                            if (comes(&o)) return true;
                }
        }
        if (!seen.insert(op).second) continue;
        bool jumps = false;
        op->walk([&](cir::GotoOp) { jumps = true; });
        if (jumps) return true;
        for (cir::FuncOp f : pf.live)
            if (all.contains(f)) f.walk([&](cir::CallOp c) {
                if (llvm::is_contained(pf.targets(c), cir::FuncOp(cast<cir::FuncOp>(op)))) todo.push_back(c);
            });
    }
    return false;
}

void Report::findRounds(const llvm::DenseSet<Operation *> &all) {
    // Code that comes by its name, or that a library calls with a stream's
    // lock held.
    for (StringRef n : {"dlopen", "dlsym", "fopencookie"}) answer.stays |= bool(symbolIn<cir::FuncOp>(module, n));
    // What a library's template calls, it may call in a loop: a predicate.
    llvm::DenseSet<Operation *> handed;
    for (cir::FuncOp f : pf.live)
        if (all.contains(f) && isSystemFunction(f))
            f.walk([&](cir::CallOp c) {
                for (cir::FuncOp g : pf.targets(c)) handed.insert(g);
            });
    for (cir::FuncOp f : pf.live) {
        if (!all.contains(f)) continue;
        const std::string base = nameOf(f.getSymName()).base;
        // The library calls it with a lock of its own held: a memory resource
        // under a pool, a stream's buffer.
        if (!isSystemFunction(f))
            answer.stays |= llvm::is_contained({"do_allocate", "do_deallocate", "overflow", "underflow", "uflow", "xsputn", "xsgetn", "sync"}, base);
        f.walk([&](cir::CallOp c) {
            cir::FuncOp g = lookupCallee(c);
            if (!g || !g.getBody().empty()) return;
            const StringRef n = g.getSymName();
            answer.stays |= !certainlyLibrary(g);
            // So it may one that it is handed.
            if (n == "qsort" || n == "bsearch" || n == "qsort_r") return;
            for (Value v : c.getArgOperands()) {
                while (auto cast = v.getDefiningOp<cir::CastOp>()) v = cast.getSrc();
                auto gg = v.getDefiningOp<cir::GetGlobalOp>();
                auto h = gg ? throughAliases(module, symbolIn<cir::FuncOp>(module, gg.getName())) : cir::FuncOp();
                answer.stays |= h && !h.getBody().empty() && !isSystemFunction(h) && !isSystemFunction(f);
            }
        });
        // By where it is, too: a program may specialise std::hash, and name a
        // C function of its own with an underscore.
        if ((isSystemFunction(f) && systemCode(f.getLoc())) || ofRuntime(f)) continue;
        f.walk([&](Operation *op) {
            if (isLoop(op) && waiting.hears(op)) answer.rounds.push_back(op);
        });
        if (!jumpsOnce(f)) f.walk([&](cir::LabelOp l) { answer.rounds.push_back(l); });
        bool again = handed.contains(f);
        f.walk([&](cir::CallOp c) {
            again = again || llvm::any_of(pf.targets(c), [&](cir::FuncOp g) { return pf.from(g).contains(f); });
        });
        if (again && waiting.hears(f)) answer.rounds.push_back(f);
    }
}

// A loop with no point in it that plainly waits for what another thread
// writes: a look at the queue that is not seen, or some other word. On the
// producer's thread it would be for ever, had the runtime not an eye on it.
// It gains nothing there.
void Report::bareLoops(const llvm::DenseSet<Operation *> &all) {
    // What another queue says comes from its other side, which is not the
    // producer's thread.
    llvm::DenseSet<Operation *> elsewhere, notItsOwn;
    for (const FusionQueue &o : queues)
        for (auto [side, other] : {std::pair{&o.pushes, &o.pops}, std::pair{&o.pops, &o.pushes}}) {
            if (&o == &q) continue;
            const bool own = !o.known || other->empty() || llvm::any_of(*other, [&](const FusionAccess &a) {
                return llvm::any_of(q.pushes, [&](const FusionAccess &p) { return p.thread == a.thread; });
            });
            for (const FusionAccess &a : *side) {
                elsewhere.insert(a.chain.begin(), a.chain.end());
                if (!own) notItsOwn.insert(a.chain.begin(), a.chain.end());
            }
        }
    for (const FusionAccess &a : q.pops)
        for (Operation *op : a.chain) elsewhere.erase(op);
    for (cir::FuncOp f : pf.live) {
        if (!all.contains(f) || isSystemFunction(f) || ofQueue(f)) continue;
        f.walk([&](Operation *loop) {
            if (!goesRound(loop) || !answer.refused.empty()) return;
            bool has = false, served = false;
            loop->walk([&](Operation *op) {
                has |= comesToQueue(op) && !elsewhere.contains(op);
                served |= notItsOwn.contains(op);
            });
            // Where it yields or sleeps it hands back, and waits like that on.
            if (has || served || WaitLoops::ends(loop) || waiting.comesToRest(loop)) return;
            if (waiting.waits(loop) && afterPoint(loop, all))
                refuse("its consumer waits in a loop for what another thread says, its producer perhaps, or for the queue in a "
                       "way that is not seen",
                       loop);
        });
    }
}

// An address of a part of the queue, or of a base of it, kept outside the
// queue's own functions: what is asked through it is not seen.
void Report::keptParts() {
    if (!answer.queue) return;
    for (cir::FuncOp f : pf.live) {
        if (isSystemFunction(f) || ofQueue(f)) continue;
        f.walk([&](cir::StoreOp st) {
            auto pt = dyn_cast<cir::PointerType>(st.getValue().getType());
            if (!pt || pt.getPointee() == answer.queue) return;
            Value from = queueReachedBy(st.getValue(), answer.queue);
            if (from && from != st.getValue())
                refuse("the address of a part of the queue is kept outside it, and what is asked through that is not seen", st);
        });
    }
}

// Whether the module makes a pthread_mutex_t of another kind than the plain
// one, or uses one that it does not make.
bool Report::otherMutexes() {
    auto named = [](Type t, StringRef n) {
        auto r = dyn_cast<cir::RecordType>(t);
        return r && r.getName() && r.getName().getValue() == n;
    };
    // By value, or what a pointer points to.
    std::function<bool(Type)> holds = [&](Type t) {
        if (auto p = dyn_cast<cir::PointerType>(t)) t = p.getPointee();
        if (named(t, "pthread_mutex_t")) return true;
        if (auto a = dyn_cast<cir::ArrayType>(t)) return holds(a.getElementType());
        auto r = dyn_cast<cir::RecordType>(t);
        return r && !r.isIncomplete() && llvm::any_of(r.getMembers(), [&](Type m) { return !isa<cir::PointerType>(m) && holds(m); });
    };
    for (cir::FuncOp f : module.getOps<cir::FuncOp>()) {
        if (f.getBody().empty() && holds(f.getFunctionType().getReturnType())) return true;
    }
    return module
        .walk([&](Operation *op) {
            bool other = false;
            if (auto g = dyn_cast<cir::GlobalOp>(op)) other = !g.getInitialValue() && holds(g.getSymType());
            // An attribute may say anything.
            if (auto c = dyn_cast<cir::CallOp>(op); c && c.getNumOperands() == 2)
                if (cir::FuncOp f = lookupCallee(c); f && f.getSymName() == "pthread_mutex_init") {
                    auto k = c.getOperand(1).getDefiningOp<cir::ConstantOp>();
                    auto null = k ? dyn_cast<cir::ConstPtrAttr>(k.getValue()) : cir::ConstPtrAttr();
                    other = !null || !null.isNullValue();
                }
            // Each kind but the plain one has a number.
            op->getAttrDictionary().walk([&](cir::ConstRecordAttr a) { other |= named(a.getType(), "__pthread_mutex_s"); });
            // So a constructor writes an initialiser.
            if (auto m = dyn_cast<cir::GetMemberOp>(op); m && m.getName() == "__kind")
                for (Operation *u : op->getUsers()) {
                    auto st = dyn_cast<cir::StoreOp>(u);
                    auto c = st ? st.getValue().getDefiningOp<cir::ConstantOp>() : cir::ConstantOp();
                    auto n = c ? dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
                    other |= !n || n.getValue() != 0;
                }
            return other ? WalkResult::interrupt() : WalkResult::advance();
        })
        .wasInterrupted();
}

// Whether the lock that is taken here is certain not to know its owner: a
// std::mutex, by itself or in a guard of the library's, or a pthread_mutex_t
// where all are plain. Any other may, a class of the program's own as well.
bool Report::plainLock(cir::CallOp c) {
    cir::FuncOp f = lookupCallee(c);
    if (!f) return false;
    const bool posix = f.getSymName() == "pthread_mutex_lock" || f.getSymName() == "pthread_mutex_trylock";
    if (posix) {
        if (!others) others = otherMutexes();
        return !*others;
    }
    if (!isSystemFunction(f)) return false;
    return llvm::all_of(c.getArgOperands(), [](Value v) {
        auto p = dyn_cast<cir::PointerType>(v.getType());
        auto r = p ? dyn_cast<cir::RecordType>(p.getPointee()) : cir::RecordType();
        if (!r || !r.getName()) return !p;
        StringRef n = r.getName().getValue();
        for (StringRef guard : {"std::lock_guard<", "std::unique_lock<", "std::scoped_lock<"})
            if (n.consume_front(guard)) {
                n.consume_back(">");
                llvm::SmallVector<StringRef, 2> of;
                n.split(of, ", ");
                return llvm::all_of(of, [](StringRef m) { return m == "std::mutex"; });
            }
        return n == "std::mutex";
    });
}

// Why the consumer may have to wait here for another thread. With a lock in
// its hands that knows its owner it cannot change threads, so what is not
// known not to wait counts.
std::optional<BlockingSite> Report::mayWait(Operation *op) {
    if (!quiet) {
        auto refused = [](Operation *at, std::string why) {
            return BlockingSite{at, BlockingKind::Refused, std::move(why), cir::FuncOp(), false, {}, {}};
        };
        quiet.emplace(
            module, BlockingKinds{BlockingKind::Allocates, BlockingKind::Throws, BlockingKind::MayThrow},
            [this, refused](Operation *op, bool) -> std::optional<BlockingSite> {
                auto f = op->getParentOfType<cir::FuncOp>();
                if (auto c = dyn_cast<cir::CallOp>(op)) {
                    cir::FuncOp g = lookupCallee(c);
                    if (g && g.getBody().empty() && llvm::any_of(c.getArgOperands(), [](Value v) {
                            while (auto cast = v.getDefiningOp<cir::CastOp>()) v = cast.getSrc();
                            auto p = dyn_cast<cir::PointerType>(v.getType());
                            return p && isa<cir::FuncType>(p.getPointee());
                        }))
                        return refused(op, "hands a function to " + g.getSymName().str());
                } else if (f && !isSystemFunction(f) &&
                           ((goesRound(op) && !WaitLoops::ends(op) && waiting.hears(op)) ||
                            (isa<cir::LabelOp>(op) && !jumpsOnce(f) && waiting.hears(f)))) {
                    return refused(op, "goes round for what another thread may say");
                }
                return std::nullopt;
            },
            [](Operation *op) {  // they let go, throw or ask the time
                auto c = dyn_cast<cir::CallOp>(op);
                cir::FuncOp g = c ? lookupCallee(c) : cir::FuncOp();
                if (!g) return false;
                const StringRef n = g.getSymName();
                return n == "pthread_mutex_unlock" || n == "pthread_rwlock_unlock" || n == "pthread_mutex_consistent" ||
                       (n.starts_with("_ZSt") && n.contains("__throw_")) || n == "clock_gettime" || n == "gettimeofday" ||
                       (n.starts_with("_ZNSt6chrono") && n.ends_with("3nowEv"));
            });
    }
    return quiet->at(op);
}

void Report::locks(const llvm::DenseSet<Operation *> &all) {
    const CriticalSections sections(module);
    // The section a call that takes a lock begins, where one is seen.
    auto begins = [&](cir::CallOp c) -> const CriticalSection * {
        for (const CriticalSection &s : sections.in(c->getParentOfType<cir::FuncOp>()))
            if (s.lock == c.getOperation()) return &s;
        return nullptr;
    };
    // Whether that is let go in the function that takes it: by an unlock in
    // its block, or with a lock object that is a local of it and stays one.
    auto closes = [&](cir::CallOp c) {
        const CriticalSection *s = begins(c);
        if (!s) return false;
        if (s->unlock) return true;
        if (c.getArgOperands().empty()) return false;
        auto slot = c.getArgOperands()[0].getDefiningOp<cir::AllocaOp>();
        if (!slot || slot.getName() == "__retval" || slot.getName() == "agg.result") return false;
        for (Operation *u : slot->getUsers())
            if (auto uc = dyn_cast<cir::CallOp>(u)) {
                const std::string by = lookupCallee(uc) ? nameOf(lookupCallee(uc).getSymName()).base : "";
                if (by == "move" || by == "forward" || by == "release" || by == "swap") return false;
            }
        return true;
    };
    // Functions that come back with a lock they took, as far as is seen.
    auto called = [&](cir::CallOp c) {
        llvm::SmallVector<cir::FuncOp, 4> to = pf.targets(c);
        if (cir::FuncOp f = lookupCallee(c); f && !llvm::is_contained(to, f)) to.push_back(f);
        return to;
    };
    llvm::DenseMap<Operation *, bool> memo;
    std::function<bool(cir::FuncOp)> holds;
    // Of those, the ones whose address is taken: a call through a pointer may
    // be of one, where the type is its own or tells nothing.
    llvm::SetVector<Operation *> byAddress;
    auto held = [&](cir::CallOp c) {
        const auto to = called(c);
        if (llvm::any_of(to, holds)) return true;
        if (!c.isIndirect() || lookupCallee(c) || VirtualCallees::isVirtual(c)) return false;
        auto p = dyn_cast<cir::PointerType>(c->getOperand(0).getType());
        return llvm::any_of(byAddress, [&](Operation *g) {
            return to.empty() || !p || p.getPointee() == cast<cir::FuncOp>(g).getFunctionType();
        });
    };
    holds = [&](cir::FuncOp f) {
        if (takesLock(f)) return true;
        if (!f || f.getBody().empty()) return false;
        auto [it, fresh] = memo.try_emplace(f, false);
        if (!fresh) return it->second;
        bool any = false;
        f.walk([&](cir::CallOp c) { any |= held(c) && !closes(c); });
        return memo[f] = any;
    };
    llvm::SetVector<Operation *> taken;
    if (auto uses = SymbolTable::getSymbolUses(&module.getBodyRegion()))
        for (const SymbolTable::SymbolUse &u : *uses)
            if (!isa<cir::CallOp>(u.getUser()))
                if (auto f = throughAliases(module, module.lookupSymbol<cir::FuncOp>(u.getSymbolRef().getRootReference()))) taken.insert(f);
    for (bool more = true; more;) {
        more = false;
        for (Operation *f : taken) more |= holds(cast<cir::FuncOp>(f)) && byAddress.insert(f);
        memo.clear();
    }
    // The consumer: no point while it holds one, nor where it yields.
    auto isPoint = [&](Operation *op) { return comesToQueue(op) || (isa<cir::CallOp>(op) && waiting.rests(op)); };
    Operation *consumerLocks = nullptr;
    // One that runs on top of the consumer runs within the push as well.
    llvm::DenseSet<Operation *> above;
    for (const FusionQueue *o : onTop())
        for (Operation *f : consumers(*o)) above.insert(f);
    for (cir::FuncOp f : pf.live) {
        if (!above.contains(f)) continue;
        f.walk([&](cir::CallOp c) {
            if (!held(c)) return;
            if (!consumerLocks || isSystemFunction(consumerLocks->getParentOfType<cir::FuncOp>())) consumerLocks = c;
            if (!all.contains(f)) return;
            if ((!reach.contains(f) && !waiting.rests(f)) || isSystemFunction(f)) return;
            const CriticalSection *s = closes(c) ? begins(c) : nullptr;
            if (!s) return refuse("its consumer takes a lock that is not seen to be let go before it comes back to the queue", c);
            for (Operation *op : s->inside)
                if (isPoint(op)) return refuse("its consumer comes to the queue with a lock held", c);
        });
    }
    // One that waits for a lock goes to its own thread, unless it is never
    // asked to change threads.
    if (answer.stays)
        for (cir::FuncOp f : pf.live)
            if (all.contains(f) && !isSystemFunction(f))
                f.walk([&](cir::CallOp c) {
                    if (held(c)) refuse("its consumer may wait for a lock whose holder waits for the producer, and calls code that is not known "
                                        "not to mind on which thread it is, so it cannot go to its own", c);
                });
    // Nor can it go with a lock that knows its owner. Such a one may be held
    // from where it is taken to an unlock in the same block, or to that
    // block's end where a guard has it; else anywhere in the function.
    auto mayHold = [&](cir::CallOp c, Operation *op) {
        if (!closes(c)) return true;
        Operation *unlock = begins(c)->unlock;
        if (!unlock && c.getNumOperands() == 1) return true;
        Operation *in = c->getBlock()->findAncestorOpInBlock(*op);
        return in && c->isBeforeInBlock(in) && !(unlock && !in->isBeforeInBlock(unlock));
    };
    for (cir::FuncOp f : pf.live) {
        if (!all.contains(f) || isSystemFunction(f) || ofRuntime(f)) continue;
        f.walk([&](cir::CallOp c) {
            if (!answer.refused.empty() || !held(c) || plainLock(c)) return;
            f.walk<WalkOrder::PreOrder>([&](Operation *o) {
                if (o == c || o == f || !mayHold(c, o)) return WalkResult::advance();
                // An operation with a body is asked for what it is, not for
                // what is in it.
                auto why = mayWait(o);
                if (!why) return WalkResult::advance();
                refuse("its consumer may wait for its producer while it holds a lock that may know its owner, so that it cannot go to its "
                       "own thread: it " + why->why,
                       o);
                return WalkResult::interrupt();
            });
        });
    }
    // A stream's, which whatever the consumer prints takes unseen.
    for (cir::FuncOp f : pf.live)
        f.walk([&](cir::CallOp c) {
            if (cir::FuncOp g = lookupCallee(c); g && g.getSymName() == "flockfile")
                refuse("the program takes a stream's lock, which printing takes too", c);
        });
    if (!consumerLocks) return;
    // The producer: no push while it holds one.
    for (const FusionAccess &a : q.pushes)
        for (Operation *op : a.chain) {
            auto f = op->getParentOfType<cir::FuncOp>();
            if (isSystemFunction(f)) continue;
            f.walk([&](cir::CallOp c) {
                if (c.getOperation() == op || !held(c)) return;
                const CriticalSection *s = closes(c) ? begins(c) : nullptr;
                if (!s) refuse("its producer takes a lock that is not seen to be let go before the push, and its consumer may take one", c);
                else if (s->contains(op)) refuse("its producer holds a lock at the push, and its consumer may take one", c);
            });
        }
}

// What the consumer does to the queue but take from it. In the queue's own
// functions nothing is marked: the call of one is.
void Report::looks() {
    llvm::DenseSet<Operation *> done;
    llvm::StringSet<> own;
    for (auto *side : {&q.pushes, &q.pops})
        for (const FusionAccess &a : *side) {
            done.insert(a.op);
            if (Value own = ownQueue(a.op); own && !answer.queue) {
                answer.queue = cast<cir::PointerType>(own.getType()).getPointee();
                queueClasses.insert(recordName(answer.queue).str());
            }
            auto call = dyn_cast<cir::CallOp>(a.op);
            cir::FuncOp f = call ? lookupCallee(call) : cir::FuncOp();
            if (!f) continue;
            if (const std::string c = nameOf(f.getSymName()).context; !c.empty()) own.insert(c);
            // The two spell a template's arguments each its own way.
            const std::string cls = squashSpaces(nameOf(f.getSymName()).context);
            for (Value v : call.getArgOperands())
                if (auto pt = dyn_cast<cir::PointerType>(v.getType()); pt && !answer.queue)
                    if (const StringRef n = recordName(pt.getPointee()); !n.empty() && squashSpaces(n) == cls)
                        answer.queue = pt.getPointee();
        }
    const llvm::DenseSet<Operation *> all = consumers();
    // Else a C queue's: what its functions are handed first.
    if (!answer.queue)
        for (const FusionAccess &a : q.pushes)
            if (auto call = dyn_cast<cir::CallOp>(a.op); call && !call.getArgOperands().empty() && !answer.queue)
                if (auto pt = dyn_cast<cir::PointerType>(call.getArgOperands()[0].getType()); pt && !recordName(pt.getPointee()).empty())
                    answer.queue = pt.getPointee();
    if (!answer.queue) return refuse("which class it is of is not seen", q.at);
    for (cir::FuncOp f : pf.live) {
        if (!all.contains(f) || ofQueue(f) || !answer.queue) continue;
        f.walk([&](Operation *op) {
            if (done.contains(op)) return;
            // A call, or a read or write of the queue's memory; its address
            // may be handed about.
            if (!isa<cir::CallOp>(op)) {
                llvm::SmallVector<MemoryAccess, 2> ma;
                memoryAccesses(op, ma);
                if (llvm::none_of(ma, [&](const MemoryAccess &m) { return m.addr && queueReachedBy(m.addr, answer.queue); })) return;
            }
            const auto reached = queuesReached(op, answer.queue);
            if (reached.empty()) return;
            if (auto call = dyn_cast<cir::CallOp>(op)) {
                cir::FuncOp g = lookupCallee(call);
                // Handed the queue as it is, the program's own function is
                // read for itself.
                const bool whole = llvm::any_of(reached, [&](Value v) { return llvm::is_contained(call.getArgOperands(), v); });
                const auto to = pf.targets(call);
                if (whole && (g ? !ofQueue(g) : !to.empty() && llvm::none_of(to, [&](cir::FuncOp t) { return ofQueue(t); }))) return;
                if (const Name n = g ? nameOf(g.getSymName()) : Name(); n.ctor || n.dtor) return;
            }
            answer.looks.push_back(op);
        });
    }
    for (cir::FuncOp f : pf.live) {
        if (!all.contains(f)) continue;
        f.walk([&](Operation *op) {
            auto call = dyn_cast<cir::CallOp>(op);
            const bool own = op->getDialect() && op->getDialect()->getNamespace() == "wtc";
            if (done.contains(op) || !(own || (call && !ofRuntime(f) && ofRuntime(lookupCallee(call))))) return;
            auto pop = dyn_cast<QueuePopOp>(op);
            auto push = dyn_cast<QueuePushOp>(op);
            if ((pop && pop.getWait()) || (push && push.getWait()))
                refuse("its consumer waits in an operation on another wtc::queue", op);
            answer.guards.push_back(op);
        });
    }
    findPoints(all);
    findRounds(all);
    bound(all);
    waitingPop();
    // Each push would be made on top of the one that takes it.
    for (const FusionQueue *o : onTop())
        for (const FusionAccess &a : o->pops)
            if (o != &q && llvm::any_of(q.pushes, [&](const FusionAccess &p) { return p.thread == a.thread; }))
                refuse("the queues to fuse go round in a ring, from its consumer back to its producer; leave one out", o->at);
    keptParts();
    bareLoops(all);
    locks(all);
}

}  // namespace

llvm::SmallVector<Value, 2> queuesReached(Operation *op, Type queue) {
    llvm::SmallVector<Value, 2> out;
    for (Value v : op->getOperands())
        if (Value q = queueReachedBy(v, queue); q && !llvm::is_contained(out, q)) out.push_back(q);
    return out;
}

// The bytes from a std::optional to its flag: past what it holds, in the
// innermost of its first members that has two.
static std::optional<uint64_t> engagedAt(Type t, const DataLayout &layout) {
    if (!recordName(t).starts_with("std::optional<")) return std::nullopt;
    for (unsigned i = 0; i < 8; ++i) {
        auto r = dyn_cast<cir::RecordType>(t);
        if (!r || r.isUnion() || r.getMembers().empty()) return std::nullopt;
        if (r.getMembers().size() > 1 && isa<cir::BoolType>(r.getMembers()[1])) return layout.getTypeSize(r.getMembers()[0]);
        t = r.getMembers()[0];
    }
    return std::nullopt;
}

Value ownQueue(Operation *op) {
    Value v;
    if (auto push = dyn_cast<QueuePushOp>(op)) v = push.getQueue();
    if (auto pop = dyn_cast<QueuePopOp>(op)) v = pop.getQueue();
    auto from = v ? v.getDefiningOp<UnrealizedConversionCastOp>() : UnrealizedConversionCastOp();
    if (!from || from.getNumOperands() != 1 || !isa<cir::PointerType>(from.getOperand(0).getType())) return {};
    return from.getOperand(0);
}

FusionAsk fusionAsk(cir::CallOp call, bool pop) {
    FusionAsk ask;
    ask.after = call;
    cir::FuncOp f = lookupCallee(call);
    const std::string base = f ? nameOf(f.getSymName()).base : "";
    ask.stays = !pop || ((StringRef(base).contains_insensitive("front") || StringRef(base).contains_insensitive("peek")) &&
                         !StringRef(base).contains_insensitive("pop"));
    const DataLayout layout = DataLayout::closest(call);
    auto optional = [&](Value at) {
        auto pt = at ? dyn_cast<cir::PointerType>(at.getType()) : cir::PointerType();
        auto flag = pt ? engagedAt(pt.getPointee(), layout) : std::nullopt;
        if (!flag) return false;
        ask.kind = FusionAsk::Optional, ask.optional = at, ask.engaged = *flag;
        return true;
    };
    if (call.getNumResults() == 0) {
        // Handed the place it is to return in.
        if (!call.getArgOperands().empty() && call.getArgOperands()[0].getDefiningOp<cir::AllocaOp>())
            optional(call.getArgOperands()[0]);
        ask.takes = pop && ask.kind == FusionAsk::Unsaid;
        return ask;
    }
    Value r = call->getResult(0);
    if (isa<cir::BoolType>(r.getType())) {
        // empty() and the like say the contrary; of another question that is
        // not a pop's nothing is known.
        const std::string low = StringRef(base).lower();
        const bool contrary = !pop && (low == "empty" || StringRef(low).ends_with("isempty") || StringRef(low).ends_with("_empty")) &&
                              !StringRef(low).contains("not");
        ask.kind = contrary ? FusionAsk::False : pop ? FusionAsk::True : FusionAsk::Unsaid;
    } else if (isa<cir::PointerType>(r.getType())) {
        ask.kind = pop || StringRef(base).contains("front") || StringRef(base).contains("peek") ||
                           StringRef(base).contains("Read") || StringRef(base).contains("read")
                       ? FusionAsk::True
                       : FusionAsk::Unsaid;
    } else {
        // A small struct comes back as a number, and is stored through a cast.
        bool whole = isa<cir::IntType>(r.getType());
        for (Operation *u : r.getUsers())
            if (auto st = dyn_cast<cir::StoreOp>(u); st && st.getValue() == r) {
                Value at = st.getAddr();
                while (auto c = at.getDefiningOp<cir::CastOp>()) at = c.getSrc();
                if (at != st.getAddr()) whole = false;
                if (optional(at)) {
                    ask.after = st;
                    continue;
                }
                for (Operation *v : at.getUsers())
                    if (auto c = dyn_cast<cir::CastOp>(v); c && c->getBlock() == st->getBlock()) {
                        whole = false;
                        if (ask.kind != FusionAsk::Optional && st->isBeforeInBlock(c) && optional(c)) ask.after = c;
                    }
            }
        // How many there are, or were taken.
        const bool counts = llvm::is_contained({"size", "available", "count", "read_available", "readAvailable", "size_approx",
                                                "sizeGuess"}, base) ||
                            ((pop || StringRef(base).starts_with("consume")) && whole && cast<cir::IntType>(r.getType()).isUnsigned());
        if (whole && counts) ask.kind = FusionAsk::Count;
    }
    return ask;
}

FusionAnswer reportFusion(ModuleOp module, llvm::ArrayRef<FusionQueue> queues, size_t i, PathFields &fields, bool fuse) {
    return Report(module, queues, i, fields).run(fuse);
}

}  // namespace mlir::wtc
