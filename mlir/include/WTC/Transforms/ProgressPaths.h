#pragma once

// The progress of the program's own loops (docs/progress.md, "Loops").
//
// The progress check reached every blocking call and judged no loop: a
// loop that spins on an atomic until another thread sets it reaches
// nothing blocking and is still not lock-free. A loop is classified here
// by what its exit depends on:
//
//   counted   a `for` whose trip count the program fixes (loopTrips in
//             Utils.h): it multiplies its body's bound, and its level is
//             its body's;
//   retry     every way round the loop is one another thread's progress
//             sent it: a compare-and-swap failed because the location had
//             changed since it was read, two reads of a location differed,
//             or the loop helped a location on along a chain of links
//             (LoopPaths.h). Lock-free, with no bound; a single-writer
//             retry (the location is a local that no other thread can name)
//             never fails and runs once;
//   wait      the exit depends on what another thread writes, and some way
//             round has no such reason: a spin on a flag, a spin lock, a
//             ticket, a compare-and-swap whose expected value is not the
//             value just read;
//   dual      the exit depends on whether a queue had an element: a wait
//             for data, which is the request of a dual operation
//             (partial), not a wait for another operation in progress;
//   unknown   anything else: the exit depends on the thread's own data
//             only, or every way round counts a variable of the loop's own
//             towards a bound, or walks a list. Finite, no other thread can
//             stretch it, and no number can be printed;
//   forever   no exit at all: a constant true condition and nothing that
//             breaks out or returns. It does not complete, which no
//             requirement allows; one that polls a queue on the way is a
//             dual wait that never ends, one that reads what other threads
//             write a wait.
//
// A function that calls itself, directly or through others, is a loop
// too: what decides whether it calls again is read as an exit is.
//
// What the exit depends on is the backward slice of the loop's condition
// and of the conditions under which it breaks, returns or continues. The
// slice goes through memory: a value loaded depends on every value the
// loop may have stored there, by itself or in what it calls, whether the
// place is a variable, a member, a global or something a pointer or a
// lambda's capture leads to, and on the conditions under which it stored
// it. Two places are told apart by what they are: a variable whose address
// goes nowhere by its members, any other by the global, the record and
// field, or the type. An operation that is not on the list of those read
// (OpReading.h) is one another thread may answer.
//
// What the slice does not count is a plain load of what the loop itself
// does not write, even in a loop that synchronises: in a program without
// data races another thread cannot write it while the loop runs. For its
// write would have to come, in the order of happens-before, after this
// loop's read in one iteration and before the read in the next, in every
// run; and since the loop, whose exit depends on nothing another thread
// writes atomically, does not wait between the two, there is a run in
// which it reads again before the other thread writes, which is a race.
// That is an assumption, listed in docs/progress.md.
//
// Code older than the language's atomics races on purpose: it spins on a
// plain variable, and keeps the compiler from reading it once by a barrier
// in the loop (asm volatile("" ::: "memory"), a fence, cpu_relax()). A
// loop with one says itself that memory changes under it, and there a
// plain load of memory of others counts as an atomic one.

#include "WTC/Progress.h"
#include "WTC/Transforms/Blocking.h"
#include "WTC/Transforms/LoopPaths.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace mlir::wtc {

enum class LoopKind { Counted, Retry, SingleWriter, Wait, Dual, Unknown, Forever };

struct LoopClass {
    LoopKind kind = LoopKind::Unknown;
    Count trips = Count::unbounded();  // Counted: the trip count; SingleWriter: one
    std::string why;                    // in words, for a note
    Operation *evidence = nullptr;      // what the exit depends on, when there is one
};

class LoopClassifier {
public:
    explicit LoopClassifier(ModuleOp module) : module(module) {}

    // A cir.for, cir.while or cir.do.
    LoopClass classify(Operation *loop);
    // A goto: control flow the regions do not show, which may be a loop.
    // Classified as a loop whose body is the whole function.
    LoopClass classifyGoto(cir::GotoOp go);

    // A call by which a function calls itself again, directly or through
    // others: classified as a loop whose body is the functions of the
    // cycle. Nothing for any other call.
    std::optional<LoopClass> classifyRecursion(cir::CallOp call);

    // The level a loop of this class gives its path.
    static Level levelOf(const LoopClass &c);

private:
    // What a value may depend on, as flags.
    enum Ev : unsigned {
        evCas = 1,        // a compare-and-swap's result
        evRead = 2,       // an atomic or volatile load
        evPop = 4,        // whether a queue had an element
        evRmw = 8,        // an exchange, a test-and-set or a fetch-and-op's result
        evConstCas = 16,  // a compare-and-swap of an expected value the loop sets itself
        evHelperCas = 32, // a compare-and-swap inside a helper of the program's
        evNotRead = 64,   // an operation that is not on the list of those read
    };
    struct Evidence {
        unsigned flags = 0;
        Operation *cas = nullptr;
        Operation *read = nullptr;
        Operation *pop = nullptr;
        Operation *rmw = nullptr;
        Operation *notRead = nullptr;
        Value casObject;             // the object of the compare-and-swap, where it is a call's `this`
    };

    // A place in memory. `own`: a variable whose address goes nowhere, told
    // apart by its members (`path`, -1 for an element, -2 for a step that is
    // not read). Any other by the object it is in, when that is a variable
    // or a global; the record and field of the last member step; and the
    // type of what is there.
    struct Place {
        cir::AllocaOp own;
        llvm::SmallVector<int, 4> path;
        const void *object = nullptr;
        bool variable = false;  // the object is a variable
        Type record;
        int member = -1;
        Type type;
        bool operator<(const Place &o) const {
            auto key = [](const Place &p) {
                return std::make_tuple(p.object, p.record.getAsOpaquePointer(), p.member, p.type.getAsOpaquePointer());
            };
            return key(*this) < key(o);
        }
    };
    Place placeOf(Value address);
    static bool mayOverlap(const Place &a, const Place &b);
    bool constantPlace(const Place &p);

    // What a function reads and writes, with all it calls: the atomic
    // accesses and pops as evidence, and the plain accesses to memory of
    // its callers'.
    struct Reach {
        unsigned flags = 0;
        bool barrier = false;  // tells the compiler that memory may have changed
        std::set<Place> reads, writes;
    };
    const Reach &reachOf(cir::FuncOp f);

    // The code a slice is taken over: a loop, or the functions of a
    // recursion.
    struct Scope {
        llvm::SmallVector<Operation *, 2> roots;
        llvm::SmallVector<Operation *> writers;  // what may write memory
        llvm::SmallVector<cir::CallOp, 4> again; // a recursion's calls
        Operation *barrier = nullptr;            // a compiler barrier or a fence, by itself or in a call
        bool contains(Operation *op) const;
    };
    Scope scopeOf(llvm::ArrayRef<Operation *> roots);
    struct Seen {
        llvm::DenseSet<Value> values, contents;
        llvm::DenseSet<Operation *> control, writers;
        std::set<Place> places;
    };

    // `residual`: what the value depends on other than through a
    // compare-and-swap, which is then not followed.
    void slice(const Scope &sc, Value v, Evidence &ev, Seen &seen, bool residual);
    // What the memory at an address, or the places a callee reads, may have
    // been given by the scope.
    void contents(const Scope &sc, Value address, Evidence &ev, Seen &seen, bool residual);
    void contentsOf(const Scope &sc, const Place &p, Evidence &ev, Seen &seen, bool residual);
    bool mayWrite(Operation *writer, const Place &p);
    void written(const Scope &sc, Operation *writer, Evidence &ev, Seen &seen, bool residual);
    // What a call answers and writes depends on.
    void called(const Scope &sc, cir::CallOp call, Evidence &ev, Seen &seen, bool residual);
    // The conditions under which an operation of the scope runs.
    void control(const Scope &sc, Operation *op, Evidence &ev, Seen &seen, bool residual);

    // The exits of a loop: its condition, the conditions under which it
    // breaks out, returns or continues, as evidence; `none` when it has no
    // exit at all (a constant true condition and nothing that leaves).
    void exits(const Scope &sc, Operation *loop, Evidence &ev, bool residual, bool &none);
    bool metCycle = false;
    void note(Evidence &ev, unsigned flag, Operation *op);
    void noteAll(Evidence &ev, unsigned flags, Operation *op, bool constant, bool residual);
    bool setsConstantInside(const Scope &sc, Value slot);
    bool singleWriter(Value object);
    LoopClass read(Operation *loop);
    LoopClass decide(const Evidence &ev, const PathVerdict &paths);
    LoopClass waits(const Evidence &ev);

    ModuleOp module;
    LoopPaths paths;
    llvm::DenseMap<Operation *, LoopClass> classes;
    std::map<Operation *, Reach> reaches;  // whose entries stay where they are
    Reach provisional;
    llvm::DenseSet<Operation *> inProgress;
    // The cycles of the call graph: for each function in one, its number.
    void findCycles();
    bool haveCycles = false;
    llvm::DenseMap<Operation *, unsigned> cycleOf;
    std::vector<llvm::SmallVector<Operation *, 2>> cycles;
    llvm::DenseMap<unsigned, LoopClass> cycleClass;
};

// The progress of a path: what a function guarantees, composed from what
// it runs (docs/progress.md, "Composing a path").
//
//   in sequence   the level is the weaker, the steps add;
//   alternatives  (the arms of an if, a ternary, the cases of a switch)
//                 the level is the weakest, the steps are the larger,
//                 termwise;
//   a loop        by its class: a counted loop multiplies its body's steps,
//                 a retry makes the path lock-free without a bound, a wait
//                 makes it blocking, a dual wait partial, and a loop over
//                 the thread's own data leaves its steps finite but not
//                 read, unless its body takes none;
//   a call        the callee's composition, once per function; a call
//                 into a function without a body here is read as the
//                 progress check reads it (Blocking.h): one that touches
//                 only its arguments takes no step, any other blocks;
//   a wtc op      its row of the table under the counts proved for its
//                 object (wtc.producers_count, wtc.consumers_count on the
//                 queue's root), with the element's special members it
//                 runs composed as calls.
//
// Steps are the synchronising ones: the operations on wtc objects, by
// their rows, and one for each atomic access of the program's own code.
// Plain computation takes none.
struct PathProgress {
    Level level = Level::wait_free;
    bool partial = false;
    Bound bound = Bound::zero();
    Bound amortised = Bound::zero();  // the amortised bound where a row has one, else the worst case
    Alloc alloc;
    Kernel kernel = Kernel::none;
    unsigned firstUse = first_use_none;
    // The step that made the level what it is, and why; the step that made
    // the bound what it is when it is not a polynomial.
    Operation *weakest = nullptr;
    std::string weakWhy;
    // The counts the steps were instantiated with, in words, for a remark:
    // "np = 3 for @q".
    llvm::SmallVector<std::string, 2> counts;
};

class PathComposer {
public:
    explicit PathComposer(ModuleOp module);
    PathProgress of(cir::FuncOp f);
    // The counts of the object a wtc operation acts on, from its queue's
    // root; unknown when it may act on several, or its queue has none.
    ThreadCounts countsOf(Operation *op) const;
    // The queue a wtc operation acts on, by the name its root gives it.
    std::string queueName(Operation *op) const;
    LoopClassifier &loops() { return classifier; }

private:
    PathProgress op(Operation *op);
    PathProgress region(Region &r);
    PathProgress call(cir::CallOp call);
    PathProgress loop(Operation *loop);
    PathProgress enter(cir::FuncOp f);
    static PathProgress seq(PathProgress a, const PathProgress &b);
    static PathProgress alt(PathProgress a, const PathProgress &b);
    static PathProgress blocked(Operation *at, Level level, std::string why);

    ModuleOp module;
    LoopClassifier classifier;
    llvm::DenseMap<int64_t, Operation *> roots;  // queue_id -> root
    llvm::DenseMap<Operation *, PathProgress> memo;
    llvm::DenseSet<Operation *> inProgress;
    // Set when a composition met a function still being composed further
    // up: what it found is provisional and is not remembered.
    bool metCycle = false;
    ElementMembers elements;
    // Stack slots holding the shared_ptr of a borrowed pop of an inline
    // queue, which owns nothing: its members run nothing, as the progress
    // check reads them (BlockingQuery).
    llvm::DenseSet<Value> ownerlessSlots;
};

} // namespace mlir::wtc
