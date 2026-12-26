#include "WTC/Transforms/FusionReport.h"
#include "WTC/Transforms/LiftNames.h"
#include "WTC/Transforms/ClosedWorld.h"
#include "WTC/Transforms/CriticalSections.h"
#include "WTC/Transforms/LibraryModels.h"
#include "WTC/Transforms/Passes.h"
#include "WTC/Transforms/PointsTo.h"
#include "WTC/Transforms/ThreadInstances.h"
#include "WTC/Transforms/Utils.h"
#include "WTC/AssemblyNames.h"
#include "WTC/WTCAttrs.h"
#include "WTC/WTCOps.h"

using namespace mlir;
using namespace mlir::wtc;

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"

#include <functional>
#include <optional>

// For every queue object the module touches, how many threads push to it
// and how many pop from it, as a verdict written into the IR:
//
//   #wtc.topology<spsc>   one producer thread, one consumer thread
//   #wtc.topology<mpsc>   ... and so on
//   #wtc.topology<unknown> the analysis could not be sure
//
// The rule that makes the verdict usable for substitution is that every
// unresolved case maps to unknown, never to a smaller count. Substituting a
// single-producer structure into a program with two producers does not run
// slower, it races; so the analysis over-approximates threads and never
// under-approximates them.
//
// The walk over dynamic thread and function instances, which is the subtle
// part and is shared with every other analysis here, is in ThreadInstances.
//
// A queue is a place the walk names: a root (a global, a stack slot, or the
// allocation call that made a heap object) and how many bytes into it the
// queue starts. A queue that is the whole of a global or a slot carries its
// verdict on that root. One that is a member of a struct or a heap object
// carries it on the one constructor call that builds it, when one call
// builds it and nothing else; a constructor shared with another queue -- a
// struct's, run for two objects -- has a single tag for both, and both keep
// the general-purpose implementation. All objects one allocation site makes
// are one queue to the analysis: the threads of each are among the threads
// of all, so spsc for all is spsc for each.
//
// A program can also state the topology itself, by passing a tag other than
// generic to the queue's constructor. That is a claim, and it is checked:
// when the threads that use the queue certainly break it -- two threads the
// module accounts for push to it, or one that certainly stands for many --
// the build fails, naming each thread and where it touches the queue; when
// the analysis cannot tell, a warning says why; when it agrees, a remark
// says the declaration is verified.
//
// The analysis sees one module: a translation unit, or several that
// wtc-cc compiles apart and links into one with wtc-link; "unit" below is
// that module. What it assumes of the rest of the program, and what it
// checks (docs/audit.md, "Still open"): a unit
// that defines main is the program, apart from libraries, which reach the
// program's queues only through what they are handed. A unit without
// main, or one built to be linked with other files of the program
// (open-world; or named-elsewhere, the symbols those files name, which
// also stands for the rest of a unit without main), shares its external
// symbols: a function another unit may call is a root for
// any number of threads, and a queue another unit may name -- one in, or
// reachable from, a global it may name, or handed out by a function it may
// call -- escapes. A queue whose address goes to a function with no body
// here escapes in either case. Every queue of an escaping queue's type is
// unknown, and keeps the general-purpose implementation.

namespace {

// One access of a queue by one thread, kept for the declared-topology
// check, which has to name the threads it finds.
struct Access {
    Operation *op;
    unsigned thread;
    bool many;          // the thread certainly stands for several
    bool speculative;   // a thread the module cannot account for
    std::string entry;  // the function the thread starts in, demangled
    Location started;   // the spawn that starts it, or the entry for main
    bool spawned;
    bool oneOf = false;  // the operation may act on this queue or another
    const Instance *inst = nullptr;   // where the walk saw it, while the walk lives
    // The counted loop this access is credited to: the thread was started
    // by one run of that loop, and that run belongs to the constructor of
    // the object the access touches (see SideInfo::countLoop). Null when
    // the thread was started some other way, or by the loop of another
    // object's constructor.
    Operation *countLoop = nullptr;
    // With countLoop, when the loop is in a function that the run building
    // the queue calls: that call, at which the loop's count is read.
    Operation *countVia = nullptr;
    // For a put into some pool the analysis does not name -- a free of an
    // mbuf whose pool is its `pool` field, unresolved -- why; counted on
    // every pool that may hold mbufs, as one of several (oneOf).
    std::string poolWhy{};
};

struct SideInfo {
    llvm::SmallSetVector<unsigned, 4> threads;
    llvm::SmallVector<Access, 4> accesses;
    bool anyMany = false;
    // How many dynamic threads each of `threads` stands for (Instance::
    // threadCount); two instances of one thread that disagree make it
    // unbounded, which a sum can only overstate.
    llvm::DenseMap<unsigned, Count> threadCounts;
    void noteCount(const Instance &inst) {
        auto [it, fresh] = threadCounts.try_emplace(inst.thread, inst.threadCount);
        if (!fresh && !(it->second == inst.threadCount)) it->second = Count::unbounded();
    }
    // The side's threads as a number: the sum over its threads, in the
    // order they were met.
    Count total() const {
        Count n = Count::zero();
        for (unsigned t : threads) n = n + threadCounts.lookup(t);
        return n;
    }
    // 0 if nobody touches this side, 2 for "many", else 1.
    unsigned count() const {
        if (threads.empty()) return 0;
        return (anyMany || threads.size() >= 2) ? 2 : 1;
    }
    // The counted loop that starts every thread on this side, at most one
    // per iteration, when there is one: the side then has one thread at
    // most when the loop runs at most once. The walk may tell several threads
    // apart under one such loop -- a vector's emplace_back constructs the
    // thread on one of two paths -- and together they are still one per
    // iteration, which the loop's record on each instance vouches for.
    //
    // The record is read where the queue is built, as "this object's loop
    // ran at most once", so a thread counts only when the run of the loop
    // that started it is the constructor run of the object it touches:
    // a sink built with no workers, fed by the workers of a source built
    // by the same constructor, has producers started by a loop that ran
    // twice while its own ran not at all. Null when any access is not so
    // credited, is on a thread the module cannot account for, or may be
    // to another queue.
    //
    // A loop one call down from the run that built the queue (a pool's
    // create function) is the same loop for every call of that function:
    // the run is told by the call (countVia), and every access must name
    // the same one.
    Operation *countLoop() const {
        Operation *loop = nullptr, *via = nullptr;
        for (const Access &a : accesses) {
            if (!a.countLoop || a.speculative || a.oneOf) return nullptr;
            if (loop && (loop != a.countLoop || via != a.countVia)) return nullptr;
            loop = a.countLoop;
            via = a.countVia;
        }
        return loop;
    }
    Operation *countVia() const { return countLoop() ? accesses.front().countVia : nullptr; }
};

struct RootInfo {
    SideInfo producers, consumers;
};

// A queue: the root the walk names, and the queue's offset in it. Or, with
// the offset below, a member of every object of one record type, keyed by
// the constructor call that builds that member (see AbstractQueue).
using Key = std::pair<Operation *, uint64_t>;
constexpr uint64_t kAbstractOffset = ~uint64_t(0);
// With this offset, every element of an array of queues: a global, a slot
// or a heap block whose elements some access or constructor reaches with an
// index the walk cannot read (`&qs[qid]`, qid computed by the thread). The
// elements are one queue to the analysis, as the objects of one allocation
// site are: each element's threads are among the threads of all, so a
// verdict over the union holds for each, and the one constructor call that
// builds the elements, run once per element, carries it to all of them.
// What is lost is precision: two elements with one producer each count two.
constexpr uint64_t kElementsOffset = ~uint64_t(0) - 1;

// Whether `t` is an array, of arrays at any depth, of `elem`.
static bool arrayOf(Type t, Type elem) {
    bool array = false;
    while (auto a = dyn_cast_or_null<cir::ArrayType>(t)) {
        t = a.getElementType();
        array = true;
    }
    return array && elem && t == elem;
}

// A record of DPDK's of the given name.
static bool isRecordNamed(Type t, llvm::StringRef name) {
    auto rec = dyn_cast_or_null<cir::RecordType>(t);
    return rec && rec.getName() && rec.getName().getValue() == name;
}

// The pool type an mbuf's `pool` field points to (struct rte_mempool), for
// an operand that points to an mbuf or to an array of pointers to them;
// null for anything else. The field is found by its type, at any depth of
// the anonymous unions and structures DPDK nests in struct rte_mbuf.
static Type poolMemberType(Type t, unsigned depth) {
    auto rec = dyn_cast_or_null<cir::RecordType>(t);
    if (!rec || rec.isIncomplete() || depth > 4) return Type();
    for (Type m : rec.getMembers()) {
        if (auto p = dyn_cast<cir::PointerType>(m); p && isRecordNamed(p.getPointee(), "rte_mempool"))
            return p.getPointee();
        if (Type inner = isa<cir::PointerType>(m) ? Type() : poolMemberType(m, depth + 1)) return inner;
    }
    return Type();
}
static Type mbufPoolType(Type operand) {
    auto p = dyn_cast<cir::PointerType>(operand);
    Type t = p ? p.getPointee() : Type();
    if (auto pp = dyn_cast_or_null<cir::PointerType>(t)) t = pp.getPointee();
    return isRecordNamed(t, "rte_mbuf") ? poolMemberType(t, 0) : Type();
}
static bool isMbufPointer(Type t) {
    auto p = dyn_cast<cir::PointerType>(t);
    Type e = p ? p.getPointee() : Type();
    if (auto pp = dyn_cast_or_null<cir::PointerType>(e)) e = pp.getPointee();
    return isRecordNamed(e, "rte_mbuf");
}

static bool isNullPointer(Value v);
static bool firstArgIsSret(cir::FuncOp f);
static std::optional<int64_t> constantInteger(Value v, unsigned depth);

// A queue the walk cannot place but can name by type: a member at a known
// offset of a record, reached through a pointer the walk cannot follow --
// `this->q_` in a worker whose `this` came through a tuple or a shared_ptr.
// Every runtime object of the record is one of the objects the walk placed
// or "some object of the record", so the member's threads over all objects
// are at least each object's, and a verdict over the union holds for each.
// The verdict is carried by the one constructor call that builds the
// member, and the tag it is rewritten to applies to every object, which
// the union covers. What is lost is precision: two objects with one thread
// each are counted together.
struct AbstractQueue {
    Type record;
    uint64_t offset;
    std::string member;
};

class QueueOwnershipAnalysisPass
    : public PassWrapper<QueueOwnershipAnalysisPass, OperationPass<ModuleOp>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(QueueOwnershipAnalysisPass)

    QueueOwnershipAnalysisPass() = default;
    QueueOwnershipAnalysisPass(const QueueOwnershipAnalysisPass &other) : PassWrapper(other) {}

    StringRef getArgument() const final { return "queue-ownership-analysis"; }
    StringRef getDescription() const final {
        return "Count the threads that push to and pop from each wtc queue and write the "
               "verdict into the IR as #wtc.topology; unresolved cases yield unknown";
    }
    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<mlir::wtc::WTCDialect>();
        registry.insert<cir::CIRDialect>();
    }

    void runOnOperation() override;

private:
    ModuleOp module;
    llvm::MapVector<Key, RootInfo> roots;          // in discovery order
    llvm::DenseSet<Type> poisonedTypes;            // queue object types with an unresolvable access
    llvm::DenseSet<Operation *> poisonedOps;       // accesses already reported unresolvable
    llvm::DenseMap<Type, std::string> poisonWhy;   // the first reason, for the declared-topology check
    llvm::DenseMap<Operation *, llvm::SmallSetVector<Key, 2>> opRoots;
    // Which queues each constructor call builds, under every instance of
    // its function, and the reverse; a call whose object the walk cannot
    // name builds something unknown and is no queue's own.
    llvm::DenseMap<Operation *, llvm::SmallSetVector<Key, 2>> ctorKeys;
    llvm::DenseMap<Key, llvm::SmallSetVector<Operation *, 2>> keyCtors;
    llvm::DenseSet<Operation *> ctorUnplaced;
    llvm::DenseMap<Key, Type> keyType;             // the queue type its constructor builds
    llvm::DenseMap<Operation *, int64_t> loopIds;  // the counted spawn loops recorded, numbered
    llvm::DenseMap<Operation *, int64_t> viaIds;   // the calls that run them, when one call down
    // (record, offset) -> the queue constructor calls that build that
    // member of the record, and the abstract keys in use.
    llvm::DenseMap<std::pair<Type, uint64_t>, llvm::SmallVector<Operation *, 2>> memberCtors;
    llvm::DenseMap<Key, AbstractQueue> abstractKeys;
    // The arrays of queues counted as one (kElementsOffset), by their keys.
    llvm::DenseSet<Key> elementKeys;
    std::optional<DataLayout> layout;
    // The instance whose run built each placed queue: the instance of the
    // function holding its constructor call. kAmbiguous when two runs
    // placed one key, which is then nobody's own object.
    static const Instance *const kAmbiguous;
    llvm::DenseMap<Key, const Instance *> keyCtorInst;
    // The instance in which each queue constructor call ran, kAmbiguous
    // when it ran in several: the function holding it runs more than once.
    llvm::DenseMap<Operation *, const Instance *> ctorOpInst;
    // (closure type, field) -> every store into that field in the module;
    // empty when the field's address goes anywhere but a load or a store.
    llvm::DenseMap<std::pair<Type, unsigned>, llvm::SmallVector<cir::StoreOp, 2>> captureStores;
    ThreadInstanceWalk *walk = nullptr;
    bool globalPoison = false;   // an access with no type to poison
    unsigned remarks = 0;

    // What each modelled library function is, asked once per function and
    // per run: the walk asks of every call it visits, and the answer comes
    // from demangling the name.
    llvm::DenseMap<Operation *, LibraryQueueFunction> libraryFunctions;
    LibraryQueueFunction libraryFunction(cir::FuncOp f) {
        if (!f) return {};
        auto [it, fresh] = libraryFunctions.try_emplace(f.getOperation());
        if (fresh) it->second = libraryQueueFunction(f, namedQueues);
        return it->second;
    }
    LibraryQueueCall libraryCall(cir::CallOp call) {
        return libraryQueueCall(call, libraryFunction(lookupCallee(call)));
    }
    bool isLibraryFunction(cir::FuncOp f) { return libraryFunction(f).member; }
    // A modelled push, pop or constructor inside a modelled library's own
    // function: the library's, not the program's. rte_ring_enqueue
    // dispatches to rte_ring_sp_enqueue_bulk_elem on the ring's flags,
    // which promises nothing for the program; moodycamel's blocking queue
    // builds the queue it wraps, which is not a second queue.
    bool inLibraryBody(Operation *op) {
        auto call = dyn_cast<cir::CallOp>(op);
        if (!call || !libraryCall(call)) return false;
        auto in = op->getParentOfType<cir::FuncOp>();
        return in && isLibraryFunction(in);
    }

    // Every operation on a queue. Only a pop consumes; push and the three
    // operations of a batched run are the producer's side. A push or a pop
    // of a modelled library queue is one too, left as the call it is.
    LibraryQueueCall libraryOp(Operation *op) {
        auto call = dyn_cast<cir::CallOp>(op);
        if (!call) return {};
        LibraryQueueCall l = libraryCall(call);
        if (l.role != LibraryQueueRole::Push && l.role != LibraryQueueRole::Pop) return {};
        return l;
    }
    bool isQueueOp(Operation *op) {
        return isa<QueuePushOp, QueuePopOp, QueueBatchBeginOp, QueuePushDeferredOp, QueueBatchEndOp>(op) ||
               libraryOp(op);
    }
    bool isConsumerOp(Operation *op) {
        return isa<QueuePopOp>(op) || libraryOp(op).role == LibraryQueueRole::Pop;
    }
    Value queueOf(Operation *op) {
        if (auto o = dyn_cast<QueuePushOp>(op)) return o.getQueue();
        if (auto o = dyn_cast<QueuePopOp>(op)) return o.getQueue();
        if (auto o = dyn_cast<QueueBatchBeginOp>(op)) return o.getQueue();
        if (auto o = dyn_cast<QueuePushDeferredOp>(op)) return o.getQueue();
        if (auto o = dyn_cast<QueueBatchEndOp>(op)) return o.getQueue();
        LibraryQueueCall l = libraryOp(op);
        // A free's queue is the pool its mbuf was taken from, when the
        // analysis can name it; else the mbuf, which no pool is.
        if (l.viaMbuf != MbufFree::None)
            if (Value pool = mbufPool(op)) return pool;
        return op->getOperand(l.queueOperand);
    }

    static Type queueObjectType(Operation *root) {
        if (auto g = dyn_cast<cir::GlobalOp>(root)) return g.getSymType();
        if (auto a = dyn_cast<cir::AllocaOp>(root)) return a.getAllocaType();
        return Type();
    }

    Type queueObjectTypeOfOp(Operation *op) {
        // A free's queue is a pool, named or not: the type its mbuf's
        // `pool` field points to.
        if (LibraryQueueCall l = libraryOp(op); l.viaMbuf != MbufFree::None)
            return mbufPoolType(op->getOperand(l.queueOperand).getType());
        Value q = queueOf(op);
        if (auto qt = dyn_cast<QueueType>(q.getType())) return qt.getElementType();
        if (auto pt = dyn_cast<cir::PointerType>(q.getType())) return pt.getPointee();
        return Type();
    }

    // A call of the shim's queue constructor, or of a modelled library
    // queue's, whose first operand is the object it builds; or
    // rte_ring_create and rte_mempool_create, whose result is.
    bool isQueueConstructor(Operation *op) {
        auto call = dyn_cast<cir::CallOp>(op);
        if (!call) return false;
        if (getSemanticKind(lookupCallee(call)) == SemanticOpKind::QueueConstruction)
            return call.getNumOperands() > 0 && firstRealOperand(call) == 0 && !insideLiftedRuntime(call);
        LibraryQueueCall l = libraryCall(call);
        return l.role == LibraryQueueRole::Create ||
               (l.role == LibraryQueueRole::Construct && l.queueOperand == 0);
    }
    bool isLibraryCreate(Operation *op) {
        auto call = dyn_cast<cir::CallOp>(op);
        return call && libraryCall(call).role == LibraryQueueRole::Create;
    }
    bool isQueueOpOrConstructor(Operation *op) { return isQueueOp(op) || isQueueConstructor(op); }

    // The whole of a global or a slot of the queue's own type.
    static bool isWhole(const Key &k, Type queueTy) {
        return k.second == 0 && isa<cir::GlobalOp, cir::AllocaOp>(k.first) && queueObjectType(k.first) == queueTy;
    }
    // The queue type at a key: what its constructor builds, or the root's
    // own type for the whole of a global or a slot.
    Type queueTypeOf(const Key &k) const {
        // An array's elements: the type its constructors build -- none when
        // they build queues of different types -- or the array's own.
        if (k.second == kElementsOffset) {
            if (auto it = keyType.find(k); it != keyType.end()) return it->second;
            Type t = queueObjectType(k.first);
            bool array = false;
            while (auto a = dyn_cast_or_null<cir::ArrayType>(t)) { t = a.getElementType(); array = true; }
            return array ? t : Type();
        }
        if (Type t = keyType.lookup(k)) return t;
        return k.second == 0 ? queueObjectType(k.first) : Type();
    }
    // Whether the elements of the array at the root of `ek` are queues of
    // type `queueTy`: a constructor call builds them, or the root is a
    // global or a slot of an array of them.
    bool elementsHold(const Key &ek, Type queueTy) const {
        return (queueTy && keyType.lookup(ek) == queueTy) || arrayOf(queueObjectType(ek.first), queueTy);
    }
    // The one constructor call that builds this queue and nothing else, or
    // null with the reason.
    Operation *carrierOf(const Key &k, const char *&why) const;
    std::string labelOf(const Key &k, bool whole) const;
    // The record member a handle names, when the handle is member steps
    // from a pointer to a record, through the parameters of `inst`'s call
    // chain: the outermost record, the member's offset in it and the
    // innermost member's name. `base` receives the pointer the steps
    // started from and `baseInst` the instance it lives in.
    std::optional<AbstractQueue> memberOf(Value handle, Instance *inst, Value *base = nullptr,
                                          Instance **baseInst = nullptr);
    // Whether the object an access through an abstract key touches is the
    // one the constructor instance `holder` built: the handle's base,
    // followed through the parameters of the chain, is a load of a
    // closure's captured `this`, and every store into that capture in the
    // module stores the `this` of holder's function.
    bool sameObject(Operation *op, Instance *inst, const Instance *holder, Operation *ctor);
    // Whether `ctor`, run under holderFn -- in it, or in the function it
    // calls once -- builds the queue `offset` bytes into holderFn's
    // object (`this`).
    bool ctorBuildsAt(Operation *ctor, cir::FuncOp holderFn, uint64_t offset);
    // Whether the constructor call `ctor` ran once in the whole walk, and
    // in `holder` itself or in the run of the function holder's function
    // calls exactly once (the call the specialisation pass redirects): a
    // function that runs twice builds the queue twice, the second time
    // under the threads the first run's loop started, and the count read
    // at the second build is not theirs.
    bool ctorRunBy(Operation *ctor, const Instance *holder);
    // The abstract key for an access the walk could not place, when its
    // handle names a member one constructor call builds; registered as a
    // queue of that constructor on first use.
    std::optional<Key> abstractKey(Operation *op, Instance *inst);
    // For an allocation whose result one pointer global holds -- stored
    // there once, by the only store to that global -- the global's name,
    // so that a heap queue is named after the pointer the program uses
    // for it. Computed once.
    llvm::StringRef pointerNaming(Operation *allocation) const;
    mutable std::optional<llvm::DenseMap<Operation *, llvm::StringRef>> pointerNames;

    // An operation is poisoned once: the walk can meet the same recursive
    // function along several call strings. Only an access with no type is
    // everyone's problem; one whose type is already poisoned is not, and
    // treating the second sighting as the first case made every queue in
    // the program unknown.
    void poison(Operation *op, const Twine &why) {
        if (!poisonedOps.insert(op).second) return;
        Type t = queueObjectTypeOfOp(op);
        if (!t) globalPoison = true;
        else if (poisonedTypes.insert(t).second) poisonWhy[t] = why.str();
        op->emitRemark() << "wtc: queue access is unresolvable (" << why
                         << "); every queue of this type is now unknown";
        ++remarks;
    }

    // A recursive function's recurrences past the first are not expanded
    // (ThreadInstances.h): what they reach is walked once more, on the
    // same thread, but under one call string, and a handle that a deeper
    // call binds through the recursion's parameters may name an object the
    // walk never saw. Such an access is unresolvable. One whose handle is
    // fixed below the recursion -- a global, reached through parameters of
    // functions outside the cycle only, as ferret's loader hands
    // `&q_load_seg` to enqueue from the file helper its recursive scan
    // calls, or a pointer a global written once holds -- names the same
    // queue at every depth, on the same thread,
    // and is counted as the walk saw it. Recursion that can start a thread
    // or call through a pointer is not scoped: everything it reaches is
    // unresolvable, as before.
    void poisonReachable(cir::FuncOp f) {
        llvm::SetVector<Operation *> reach;
        llvm::DenseMap<Operation *, llvm::SmallVector<cir::CallOp, 4>> callsIn;   // callee -> its calls in reach
        bool spawnsOrIndirect = false;
        llvm::SmallVector<cir::FuncOp, 8> work{f};
        while (!work.empty()) {
            cir::FuncOp cur = work.pop_back_val();
            if (!reach.insert(cur.getOperation())) continue;
            cur.walk([&](cir::CallOp call) {
                cir::FuncOp callee = lookupCallee(call);
                if (!callee) { spawnsOrIndirect = true; return; }
                if (getSemanticKind(callee) == SemanticOpKind::ThreadSpawn) spawnsOrIndirect = true;
                if (callee.getBody().empty()) return;
                callsIn[callee.getOperation()].push_back(call);
                work.push_back(callee);
            });
        }
        // The cycle: the functions reached that reach f back.
        llvm::DenseSet<Operation *> cycle{f.getOperation()};
        for (bool grew = true; grew;) {
            grew = false;
            for (auto &[callee, calls] : callsIn)
                if (cycle.contains(callee))
                    for (cir::CallOp c : calls)
                        if (cycle.insert(c->getParentOfType<cir::FuncOp>().getOperation()).second) grew = true;
        }
        for (Operation *g : reach)
            cast<cir::FuncOp>(g).walk([&](Operation *op) {
                if (!isQueueOp(op) || inLibraryBody(op)) return;
                if (!spawnsOrIndirect && fixedBelow(queueOf(op), cast<cir::FuncOp>(g), cycle, callsIn, 0)) return;
                poison(op, "reached through recursion");
            });
    }
    // Whether a handle in g names one object whatever the recursion above
    // binds: member and constant element steps from a global, from a
    // pointer loaded from a global the program writes once, or from a
    // parameter of a function outside the cycle whose every call reached
    // from the recursion passes such a handle.
    bool fixedBelow(Value v, cir::FuncOp g, const llvm::DenseSet<Operation *> &cycle,
                    const llvm::DenseMap<Operation *, llvm::SmallVector<cir::CallOp, 4>> &callsIn,
                    unsigned depth) {
        if (depth > 16) return false;
        Value t = traceToRoot(v);
        for (unsigned steps = 0; steps < 64; ++steps) {
            if (auto gm = t.getDefiningOp<cir::GetMemberOp>()) { t = traceToRoot(gm.getAddr()); continue; }
            Value index, base;
            if (auto ps = t.getDefiningOp<cir::PtrStrideOp>()) { index = ps.getStride(); base = ps.getBase(); }
            else if (auto ge = t.getDefiningOp<cir::GetElementOp>()) { index = ge.getIndex(); base = ge.getBase(); }
            if (!base) break;
            if (!constantInteger(index, 0)) return false;
            t = traceToRoot(base);
        }
        if (t.getDefiningOp<cir::GetGlobalOp>()) return true;
        // A pointer a global holds that the program writes once: the same
        // object at every depth (the port of ferret's `q_load_seg`).
        if (auto ld = t.getDefiningOp<cir::LoadOp>())
            if (auto gg = traceToLocalRoot(ld.getAddr()).getDefiningOp<cir::GetGlobalOp>()) {
                auto g = symbolFrom<cir::GlobalOp>(gg, gg.getNameAttr());
                return g && walk && walk->singleStoredGlobalValue(g);
            }
        auto arg = dyn_cast<BlockArgument>(t);
        if (!arg || cycle.contains(g.getOperation()) || arg.getOwner() != &g.getBody().front()) return false;
        // Reached only by direct calls: its address goes nowhere else.
        auto uses = SymbolTable::getSymbolUses(g, module);
        if (!uses) return false;
        for (const SymbolTable::SymbolUse &u : *uses) {
            auto call = dyn_cast<cir::CallOp>(u.getUser());
            if (!call || call.getCalleeAttr() != u.getSymbolRef()) return false;
        }
        auto it = callsIn.find(g.getOperation());
        if (it == callsIn.end() || it->second.empty()) return false;
        for (cir::CallOp call : it->second) {
            const unsigned idx = arg.getArgNumber();
            if (idx >= call.getNumOperands()) return false;
            if (!fixedBelow(call.getOperand(idx), call->getParentOfType<cir::FuncOp>(), cycle, callsIn, depth + 1))
                return false;
        }
        return true;
    }

    // A queue's number is its position in discovery order, which follows
    // the walk and is therefore deterministic.
    // Library queues are not numbered: they carry no verdict a later pass
    // reads, and a program's shim queues keep the numbers they had.
    int64_t idOf(const Key &k) const {
        int64_t n = 0;
        for (const auto &entry : roots) {
            if (entry.first == k) return n;
            if (!libraryKeys.contains(entry.first)) ++n;
        }
        return n;
    }

    void writeVerdicts(bool capExceeded);
    // False when a declared topology is certainly broken. A summary queue
    // stands for every object one allocation site makes, and threads on two
    // of them are no proof against either.
    bool checkDeclared(Operation *root, const RootInfo &info, Topology verdict, const std::string &label,
                       llvm::ArrayRef<cir::CallOp> ctors, bool capExceeded, const char *summary, bool library,
                       Type objTy);
    // What a library queue declares on each side: many threads, one, or
    // not known before the run, with what says so.
    enum class Declared { Many, One, Unknown };
    struct LibraryDeclaration {
        Declared producers = Declared::Many, consumers = Declared::Many;
        std::string how;      // what declares a side single
        std::string unknown;  // why a side is not known
    };
    LibraryDeclaration libraryDeclared(llvm::ArrayRef<cir::CallOp> ctors, const RootInfo &info);
    // The mutex each operation of a side of a library queue runs under, as
    // the source names it, in the order of the operations; empty for none.
    // `taken`: the one mutex, a member of the object that holds the queue
    // or a global, that all of them hold, so that the threads of the side
    // take turns; empty when there is none.
    struct SideLocks {
        llvm::MapVector<Operation *, std::string> held;
        std::string taken;
    };
    SideLocks locksOf(const SideInfo &side);
    std::unique_ptr<CriticalSections> sections;   // made when first asked
    // Why a library queue of this type may be used by code the module does
    // not show, or empty: verdicts on it hold in this translation unit only.
    std::string openWhy(Type t);
    llvm::DenseMap<Type, std::string> openWhyCache;
    // A modelled push or pop whose address the program takes: calls
    // through the pointer are not counted, so every queue of its type is
    // unknown.
    void poisonAddressTakenLibraryOps();
    // Queues of a modelled library (Utils.h, LibraryQueueCall): counted and
    // checked, never rewritten, so no constructor carries a verdict.
    llvm::DenseSet<Key> libraryKeys;
    static Access accessOf(Operation *op, const Instance &inst);
    // The pool a free puts its mbuf into, when the mbuf is, in the function
    // that frees it, what an allocation from a pool handed back, and no
    // segment or buffer of another pool can be linked to it; else null,
    // with why in `why`.
    Value mbufPool(Operation *op, std::string *why = nullptr);
    // Where the program links one mbuf to another -- a chain, an indirect
    // mbuf -- so that a free reaches more than one pool; null if nowhere.
    // Computed once per run.
    Operation *mbufLinkSite();
    std::optional<Operation *> mbufLink;
    // Frees whose pool mbufPool cannot name: each puts into some pool that
    // may hold mbufs, on its thread.
    struct UnresolvedPut {
        Operation *op;
        Instance *inst;
        std::string why;
    };
    llvm::SmallVector<UnresolvedPut, 4> unresolvedPuts;
    // The pools made in this module that may hold mbufs, in the order the
    // walk met their creations.
    llvm::SmallSetVector<Key, 4> mbufPoolKeys;
    // Pools made by rte_mempool_create with no initialiser, which hold
    // mbufs only if one is handed to them later.
    llvm::SmallSetVector<Key, 4> objectPools;
    // Why a pool's put side may hold unresolved frees, or null.
    static const Access *unresolvedPutOf(const SideInfo &side) {
        for (const Access &a : side.accesses)
            if (!a.poolWhy.empty()) return &a;
        return nullptr;
    }
    // What a library queue's creation declares: a side single by bit (1:
    // one producer, 2: one consumer), as the program writes it, or not
    // known, with why.
    struct WrittenDeclaration {
        std::optional<int64_t> bits;
        std::string text;
        std::string unknown;
    };
    WrittenDeclaration writtenDeclaration(llvm::ArrayRef<cir::CallOp> ctors);
    // A call of rte_mbuf_set_user_mempool_ops or
    // rte_mbuf_set_platform_mempool_ops, which choose the ops a pool made
    // with no ops of its own takes; null if none. Computed once per run.
    Operation *defaultOpsSetter();
    std::optional<Operation *> defaultOpsSet;
    // Whether a single-thread form of a push or pop of this queue type is
    // used anywhere in the module, directly or through its address: then a
    // type whose queues are all unknown may hide a declaration.
    bool hasSingleForm(Type objTy);
    llvm::DenseMap<Type, bool> singleForm;
    // The same for the shim's own operations: a push or a pop whose symbol
    // is used other than by a call the lift turned into an operation.
    void poisonAddressTakenShimOps();
    // Queue operations in functions no thread instance reaches.
    void poisonUnreachedOps();
    // Calls of functions of DPDK's mempool and mbuf libraries that the
    // model does not read, handed a pool or an mbuf: every pool is unknown.
    void poisonUnmodelledMempoolCalls();
    // Pools that may hold mbufs although their creation suggests not: one
    // rte_pktmbuf_pool_init or rte_mempool_obj_iter is handed later.
    void addPoolsInitialisedLater(llvm::ArrayRef<Key> candidates);
    // A declaration that holds only because a side it declares single has
    // no access in this translation unit is reported as vacuously
    // satisfied, not verified: nothing here was checked on that side, and
    // whatever touches it is out of sight. Off, the report reads
    // "verified", as it did before 29 Oct, for comparison with older runs.
    Option<bool> vacuousOutcome{
        *this, "vacuous-outcome",
        llvm::cl::desc("Report a declaration that holds only because a side it declares single has no "
                       "access in this translation unit as \"vacuously satisfied\" rather than "
                       "\"verified\""),
        llvm::cl::init(true)};
    // The rest of the program (see the comment at the top of the file).
    Option<bool> openWorldOption{
        *this, "open-world",
        llvm::cl::desc("Other translation units of the program may name every symbol with external "
                       "linkage here: a unit built to be linked with other files of the program. "
                       "Assumed when the module defines no main and named-elsewhere is not given"),
        llvm::cl::init(false)};
    Option<std::string> namedElsewhereFile{
        *this, "named-elsewhere",
        llvm::cl::desc("A file of the symbols the program's other files define or reference, one per "
                       "line (what nm prints for them): each one this module defines with external "
                       "linkage may be named by another translation unit, and no other may"),
        llvm::cl::init("")};
    Option<std::string> definedElsewhereFile{
        *this, "defined-elsewhere",
        llvm::cl::desc("Of the symbols of named-elsewhere, a file of those the other files define: a "
                       "library function of such a name is the program's"),
        llvm::cl::init("")};
    Option<std::string> otherLibraries{
        *this, "other-libraries",
        llvm::cl::desc("Libraries the program is linked with beyond those of C, C++ and the compiler: each may "
                       "load code of the program's, a plugin, and hand it a queue"),
        llvm::cl::init("")};
    Option<std::string> namedQueueList{
        *this, "named-queues",
        llvm::cl::desc("Queue classes of the program's own whose threads to check, as the known libraries' are: "
                       "Class:push[,push...]:pop[,pop...][:spsc|mpsc|spmc], several separated by ;"),
        llvm::cl::init("")};
    std::vector<NamedQueue> namedQueues;
    bool namedQueuesAreHere();
    Option<unsigned long> workBudget{
        *this, "work-budget", llvm::cl::init(ClosedWorldOptions::kDefaultWorkBudget),
        llvm::cl::desc("The steps the points-to analysis may take to show that no queue escapes; spent, "
                       "every queue is unknown (0: no budget)")};
    Option<bool> factsReport{*this, "facts-report", llvm::cl::init(false),
                             llvm::cl::desc("For every queue with a verdict, say which threads it rests on, and "
                                            "what was taken for granted and not checked")};
    void reportFacts(const llvm::DenseMap<Key, Topology> &verdictOf);
    Option<bool> fusionReport{*this, "fusion-report", llvm::cl::init(false),
                              llvm::cl::desc("For every queue, say what is in the way of running its consumer on "
                                             "its producer's thread")};
    Option<std::string> fuseQueue{*this, "fuse", llvm::cl::init(""),
                                  llvm::cl::desc("Mark the queue whose name in the fusion report has this in it for "
                                                 "--wtc-fuse, or say why its consumer cannot be fused")};
    Option<bool> fuseLinked{*this, "fuse-linked", llvm::cl::init(false),
                            llvm::cl::desc("The program is linked with code that is neither the module's nor the C or C++ library's")};
    // The queues as the fusion report reads them, while the walk lives.
    // False where --fuse asks for what cannot be done.
    bool reportFusions(const llvm::DenseMap<Key, Topology> &verdictOf);
    bool markFused(const FusionQueue &q, const FusionAnswer &answer, unsigned which);
    Option<bool> explain{*this, "explain", llvm::cl::init(false),
                         llvm::cl::desc("Print what the points-to analysis did")};
    ClosedWorld world;
    std::unique_ptr<PointsTo> sets;   // solved when first asked
    PointsTo &pointsTo() {
        if (!sets) sets = PointsTo::forTopology(module, world, wholeProgram);
        return *sets;
    }
    // Whether every operation on a queue of the program is in this module.
    bool wholeProgram = false;
    std::string otherCodeWhy;   // where the command line does not say it
    // What shows that there is other code of the program's, or none: a file
    // linked with it or not known, a symbol no library defines, a file loaded
    // while the program runs, assembly that names a symbol of this module.
    // With `callsOnly`, what may call a function of the module by its name:
    // not a library, which knows none (docs/lifting.md, "The contract"), nor
    // the files listed in named-elsewhere, whose names are known.
    std::optional<std::string> otherCode(bool callsOnly = false);
    bool openWorld = false;
    std::string openWorldWhy;
    llvm::StringSet<> namedElsewhere;
    // Whether another translation unit may name this function or global,
    // and if so why, in the words of a remark.
    bool visibleElsewhere(Operation *symbol, std::string *why = nullptr);
    // Whether another file names a function by another of its symbols: an
    // alias, or a constructor or destructor by another of its variants, which
    // are one function to the program (C1 and C2; D0, D1 and D2).
    bool namedByAnotherName(Operation *symbol);
    bool otherNamesRead = false;
    llvm::DenseSet<Operation *> namedByOtherName;
    llvm::StringSet<> namedStructors;
    // Marks the functions that build queues of other files' too, for the
    // specialisation pass to choose no tag in (kSharedCopyAttrName).
    void markSharedCopies();
    // The global a counted loop's bound is read from -- at the loop, or at
    // the call that passes it (via) -- when another translation unit may
    // name it, and so write it between the queue's construction and the
    // loop; null when none.
    cir::GlobalOp boundElsewhere(Operation *loop, Operation *via) {
        auto of = [&](Value addr) -> cir::GlobalOp {
            auto gg = addr.getDefiningOp<cir::GetGlobalOp>();
            auto g = gg ? symbolIn<cir::GlobalOp>(module, gg.getName()) : cir::GlobalOp();
            return g && !g.getConstant() && visibleElsewhere(g) ? g : cir::GlobalOp();
        };
        if (auto f = dyn_cast<cir::ForOp>(loop))
            if (std::optional<CountedLoop> l = countedLoop(f))
                if (cir::GlobalOp g = of(l->bound.getAddr())) return g;
        if (auto call = dyn_cast_or_null<cir::CallOp>(via))
            for (Value v : call.getArgOperands())
                if (auto ld = v.getDefiningOp<cir::LoadOp>())
                    if (cir::GlobalOp g = of(ld.getAddr())) return g;
        return {};
    }
    // Every shim queue type a queue of which code outside this module may
    // name is poisoned: that code may push to or pop from it on threads the
    // walk never sees. A queue that cannot be shown to stay inside is
    // taken to leave.
    void poisonEscapes();
    void giveEachMakerItsOwn();
    // Why one side of a queue counts many, in the program's own terms.
    std::string whyMany(const SideInfo &side);
    // The arrays whose elements a constructor call builds one per run of a
    // loop that walks a pointer through them -- the front end's code for
    // `T qs[n];`, `new T[n]` and an array member: a slot holding the first
    // element's address, then that address stepped by a constant, and the
    // call handed what the slot holds. The roots of those arrays, or none.
    llvm::SmallVector<Operation *, 2> arrayCtorRoots(Value object, Instance *inst);
    // A side's count, as SideInfo::count, except that threads started on
    // different arms of one branch -- `if (c) spawn(a); else spawn(b);` in
    // a function that runs once -- are one: at most one of them exists.
    unsigned countOf(const SideInfo &side) const;
    std::string whyThreadMany(const Instance &inst, bool &spawned);
};

// A location as a person reads it: file:line:column, from the first file
// position a fused or named location carries.
static std::string whereOf(Location loc, bool fileOnly = false) {
    if (auto f = dyn_cast<FileLineColLoc>(loc)) {
        StringRef file = f.getFilename().getValue();
        if (fileOnly) file = llvm::sys::path::filename(file);
        return (file + ":" + Twine(f.getLine()) + ":" + Twine(f.getColumn())).str();
    }
    if (auto f = dyn_cast<FusedLoc>(loc))
        for (Location inner : f.getLocations())
            if (std::string w = whereOf(inner, fileOnly); !w.empty()) return w;
    if (auto n = dyn_cast<NameLoc>(loc)) return whereOf(n.getChildLoc(), fileOnly);
    if (auto c = dyn_cast<CallSiteLoc>(loc)) return whereOf(c.getCallee(), fileOnly);
    return "";
}

Access QueueOwnershipAnalysisPass::accessOf(Operation *op, const Instance &inst) {
    // The instance that began this thread: up the chain while the thread
    // stays the same.
    const Instance *r = &inst;
    while (r->parent && r->parent->thread == r->thread) r = r->parent;
    const bool many = inst.threadMult == Mult::Many && !inst.execUnknown;
    cir::FuncOp entry = r->func;
    cir::CallOp site = r->site;
    return Access{op,
                  inst.thread,
                  many,
                  inst.speculative,
                  llvm::demangle(entry.getSymName().str()),
                  site ? site.getLoc() : entry.getLoc(),
                  static_cast<bool>(site),
                  false,
                  &inst};
}

// An mbuf goes back to the pool its `pool` field names, the pool it was
// taken from. That is read here only when the mbuf a free is handed is, in
// the same function, the value an allocation from a pool handed back
// (rte_pktmbuf_alloc, rte_mbuf_raw_alloc, rte_pktmbuf_copy,
// rte_pktmbuf_clone), through a slot stored once. Anything else -- an mbuf
// from a ring, a burst receive, a parameter, an array of them -- names a
// pool the analysis does not follow. A free that walks a chain
// (rte_pktmbuf_free, rte_pktmbuf_free_seg, rte_pktmbuf_free_bulk) puts each
// segment, and the buffer an indirect mbuf is attached to, into its own
// pool, so where the program links mbufs it is not followed either; nor is
// rte_pktmbuf_detach, whose put is into the attached buffer's pool.
Value QueueOwnershipAnalysisPass::mbufPool(Operation *op, std::string *why) {
    auto call = cast<cir::CallOp>(op);
    const LibraryQueueCall l = libraryCall(call);
    const std::string at = whereOf(op->getLoc(), /*fileOnly=*/true);
    auto unresolved = [&](const std::string &w) {
        if (why) *why = w;
        return Value();
    };
    if (l.viaMbuf == MbufFree::Attached)
        return unresolved("an mbuf detached at " + at +
                          " puts the buffer it was attached to into that buffer's pool, which the analysis "
                          "does not name");
    if (l.viaMbuf == MbufFree::Chain)
        if (Operation *link = mbufLinkSite())
            return unresolved("an mbuf freed at " + at + " may have segments or an attached buffer from other "
                              "pools, since mbufs are linked at " + whereOf(link->getLoc(), /*fileOnly=*/true));
    if (auto c = traceToRoot(call.getOperand(l.queueOperand)).getDefiningOp<cir::CallOp>())
        if (LibraryQueueCall a = libraryCall(c); a.returnsMbuf && a.queueOperand < c.getNumOperands())
            return c.getOperand(a.queueOperand);
    return unresolved("an mbuf freed at " + at +
                      " goes back to the pool its `pool` field names, which the analysis does not resolve");
}

Operation *QueueOwnershipAnalysisPass::mbufLinkSite() {
    if (mbufLink) return *mbufLink;
    Operation *site = nullptr;
    module.walk([&](Operation *op) {
        if (auto f = op->getParentOfType<cir::FuncOp>(); f && isLibraryFunction(f)) return WalkResult::advance();
        // rte_pktmbuf_chain, rte_pktmbuf_attach and the like, or the
        // program's own `m->next = other`.
        bool links = false;
        if (auto call = dyn_cast<cir::CallOp>(op)) {
            cir::FuncOp callee = lookupCallee(call);
            links = callee && isMbufLinkFunction(callee.getSymName());
        } else if (auto st = dyn_cast<cir::StoreOp>(op)) {
            auto gm = traceToLocalRoot(st.getAddr()).getDefiningOp<cir::GetMemberOp>();
            auto pt = dyn_cast<cir::PointerType>(st.getValue().getType());
            links = gm && gm.getName() == "next" && pt && isRecordNamed(pt.getPointee(), "rte_mbuf");
        }
        if (!links) return WalkResult::advance();
        site = op;
        return WalkResult::interrupt();
    });
    mbufLink = site;
    return site;
}

Operation *QueueOwnershipAnalysisPass::defaultOpsSetter() {
    if (defaultOpsSet) return *defaultOpsSet;
    Operation *site = nullptr;
    module.walk([&](cir::CallOp call) {
        if (auto f = call->getParentOfType<cir::FuncOp>(); f && isLibraryFunction(f)) return WalkResult::advance();
        cir::FuncOp callee = lookupCallee(call);
        if (!callee || (callee.getSymName() != "rte_mbuf_set_user_mempool_ops" &&
                        callee.getSymName() != "rte_mbuf_set_platform_mempool_ops"))
            return WalkResult::advance();
        site = call;
        return WalkResult::interrupt();
    });
    defaultOpsSet = site;
    return site;
}

bool QueueOwnershipAnalysisPass::hasSingleForm(Type objTy) {
    auto [cached, fresh] = singleForm.try_emplace(objTy, false);
    if (!fresh) return cached->second;
    bool found = false;
    module.walk([&](cir::FuncOp f) {
        LibraryQueueFunction l = libraryFunction(f);
        if (l.sync != LibraryQueueSync::Single) return WalkResult::advance();
        const unsigned arg = (firstArgIsSret(f) ? 1 : 0) + l.queueArg;
        auto inputs = f.getFunctionType().getInputs();
        auto pt = arg < inputs.size() ? dyn_cast<cir::PointerType>(inputs[arg]) : cir::PointerType();
        if (!pt || pt.getPointee() == objTy) {
            found = true;
            return WalkResult::interrupt();
        }
        return WalkResult::advance();
    });
    singleForm[objTy] = found;
    return found;
}

void QueueOwnershipAnalysisPass::poisonUnmodelledMempoolCalls() {
    module.walk([&](cir::CallOp call) {
        if (auto f = call->getParentOfType<cir::FuncOp>(); f && isLibraryFunction(f)) return;
        cir::FuncOp callee = lookupCallee(call);
        if (!callee || !libraryFunction(callee).unmodelled) return;
        for (Value v : call.getArgOperands()) {
            auto pt = dyn_cast<cir::PointerType>(v.getType());
            Type poolTy = pt && isRecordNamed(pt.getPointee(), "rte_mempool") ? pt.getPointee()
                                                                               : mbufPoolType(v.getType());
            if (!poolTy) continue;
            const std::string why =
                (callee.getSymName() + " is handed " + (pt && pt.getPointee() == poolTy ? "a pool" : "an mbuf") +
                 ", and the model does not read what it puts or gets")
                    .str();
            if (poisonedTypes.insert(poolTy).second) poisonWhy[poolTy] = why;
            call.emitRemark() << "wtc: " << why << "; every queue of its type is now unknown";
            ++remarks;
            return;
        }
    });
}

void QueueOwnershipAnalysisPass::addPoolsInitialisedLater(llvm::ArrayRef<Key> candidates) {
    if (candidates.empty()) return;
    bool all = false;
    llvm::SmallSetVector<Key, 4> found;
    module.walk([&](cir::CallOp call) {
        if (all) return WalkResult::interrupt();
        if (auto f = call->getParentOfType<cir::FuncOp>(); f && isLibraryFunction(f)) return WalkResult::advance();
        cir::FuncOp callee = lookupCallee(call);
        if (!callee || (callee.getSymName() != "rte_pktmbuf_pool_init" &&
                        callee.getSymName() != "rte_mempool_obj_iter"))
            return WalkResult::advance();
        // rte_mempool_obj_iter(mp, cb, arg) with a null callback sets
        // nothing up; any other may set up mbufs.
        const unsigned k = firstRealOperand(call);
        if (callee.getSymName() == "rte_mempool_obj_iter" && k + 1 < call.getNumOperands() &&
            isNullPointer(call.getOperand(k + 1)))
            return WalkResult::advance();
        auto in = call->getParentOfType<cir::FuncOp>();
        llvm::ArrayRef<Instance *> insts = in ? walk->instancesOf(in) : llvm::ArrayRef<Instance *>();
        if (k >= call.getNumOperands() || insts.empty()) { all = true; return WalkResult::interrupt(); }
        for (Instance *inst : insts)
            for (const Place &pl : walk->resolvePlaces(call.getOperand(k), inst)) {
                if (!pl.root) { all = true; return WalkResult::interrupt(); }
                found.insert({pl.root, pl.offset});
            }
        return WalkResult::advance();
    });
    for (const Key &c : candidates)
        if (all || found.contains(c)) mbufPoolKeys.insert(c);
}

// Why one thread the walk saw stands for many: the nearest cause above the
// instance that starts it -- a spawn or a call in a loop, recursion, or a
// root nothing here accounts for. Empty when the cause is a guess (a goto
// with no loop), which the count keeps but a programmer could not act on.
// `spawned` is false when the thread is such a root itself: a function
// another file may call directly, a weaker account than the spawn that
// starts it here, when there is one.
std::string QueueOwnershipAnalysisPass::whyThreadMany(const Instance &inst, bool &spawned) {
    const Instance *start = &inst;
    while (start->parent && start->parent->thread == start->thread) start = start->parent;
    spawned = true;
    for (const Instance *q = start; q; q = q->parent) {
        cir::FuncOp f = q->func;   // op handles are not const
        cir::CallOp site = q->site;
        const std::string fn = llvm::demangle(f.getSymName().str());
        if (q->recurring) return fn + " is reached again through recursion";
        if (!site) {
            if (!q->manyRoot) return "";
            spawned = q != start;
            return spawned ? "started from " + fn + ", which may run any number of times: " + q->manyRoot
                           : fn + " may run any number of times: " + q->manyRoot;
        }
        bool known;
        const Mult m = walk->siteMult(site.getOperation(), q->parent->func, known);
        if (!known) return "";
        if (m == Mult::Many) {
            if (cir::FuncOp c = lookupCallee(site); c && c.getSymName() == "rte_eal_mp_remote_launch")
                return "started on every worker lcore at " + whereOf(site.getLoc(), /*fileOnly=*/true);
            const bool spawn = getSemanticKind(lookupCallee(site)) == SemanticOpKind::ThreadSpawn;
            return std::string(spawn ? "started" : "reached by a call") + " in a loop at " +
                   whereOf(site.getLoc(), /*fileOnly=*/true);
        }
    }
    return "";
}

llvm::SmallVector<Operation *, 2> QueueOwnershipAnalysisPass::arrayCtorRoots(Value object, Instance *inst) {
    llvm::SmallVector<Operation *, 2> out;
    auto load = object.getDefiningOp<cir::LoadOp>();
    auto slot = load ? load.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
    if (!slot) return out;
    // The call runs in a loop, and the loop steps the slot: without both,
    // the slot is a parameter or a pointer set once, and the call builds
    // one object, as any other.
    auto loop = load->getParentOfType<cir::LoopOpInterface>();
    if (!loop) return out;
    Value first;
    bool stepped = false;
    for (Operation *u : slot.getResult().getUsers()) {
        if (isa<cir::LoadOp>(u)) continue;
        auto st = dyn_cast<cir::StoreOp>(u);
        if (!st || st.getAddr() != slot.getResult()) return {};   // the address escapes
        const bool inLoop = loop.getOperation()->isProperAncestor(st);
        // A step: the slot's own value moved by a constant. One in the loop
        // is needed; others walk the same array (the cleanup's loop back).
        if (auto ps = st.getValue().getDefiningOp<cir::PtrStrideOp>()) {
            auto from = ps.getBase().getDefiningOp<cir::LoadOp>();
            auto by = traceToLocalRoot(ps.getStride()).getDefiningOp<cir::ConstantOp>();
            if (from && from.getAddr() == slot.getResult() && by) { stepped |= inLoop; continue; }
        }
        // The start, before the loop.
        if (first || inLoop) return {};
        first = st.getValue();
    }
    if (!first || !stepped) return out;
    // The start is the first element of an array the walk can place: a
    // global or a slot of an array of the type, or a heap block.
    for (const Place &pl : walk->resolvePlaces(first, inst))
        if (pl.root && !llvm::is_contained(out, pl.root)) out.push_back(pl.root);
        else if (!pl.root) return {};
    return out;
}

unsigned QueueOwnershipAnalysisPass::countOf(const SideInfo &side) const {
    const unsigned n = side.count();
    if (n != 2 || side.anyMany || side.threads.size() < 2) return n;
    for (size_t i = 0; i < side.threads.size(); ++i)
        for (size_t j = i + 1; j < side.threads.size(); ++j)
            if (!walk->exclusive(side.threads[i], side.threads[j])) return n;
    return 1;
}

// Two threads that each touch the side, or one that stands for many and
// why. The first explained access answers: one cause is what a programmer
// needs to look at, and every access of one thread shares it.
std::string QueueOwnershipAnalysisPass::whyMany(const SideInfo &side) {
    std::string weak;
    for (const Access &a : side.accesses) {
        if (!a.many || !a.inst) continue;
        bool spawned;
        std::string w = whyThreadMany(*a.inst, spawned);
        if (w.empty()) continue;
        if (spawned) return w;
        if (weak.empty()) weak = std::move(w);
    }
    if (!weak.empty()) return weak;
    if (side.threads.size() >= 2) {
        llvm::SmallVector<std::string, 4> named;
        llvm::SmallSet<unsigned, 4> seen;
        for (const Access &a : side.accesses) {
            if (!seen.insert(a.thread).second) continue;
            std::string w = whereOf(a.started, /*fileOnly=*/true);
            named.push_back(a.entry + (w.empty() ? "" : (a.spawned ? " started at " : " at ") + w));
        }
        std::string out = std::to_string(side.threads.size()) + " threads: ";
        for (size_t i = 0; i < named.size() && i < 3; ++i) out += (i ? ", " : "") + named[i];
        if (named.size() > 3) out += ", ...";
        return out;
    }
    return "";
}

const Instance *const QueueOwnershipAnalysisPass::kAmbiguous = reinterpret_cast<const Instance *>(1);

// A parameter names what the instance's call site passed, as a place is
// resolved: once per call string, so a helper that takes the queue by
// reference contributes, under each of its instances, the member that
// instance's site handed it. Null when a parameter has no site to read.
static Value throughParameters(Value t, Instance *&inst) {
    for (unsigned hops = 0; hops < 64; ++hops) {
        auto arg = dyn_cast<BlockArgument>(t);
        if (!arg) return t;
        if (!inst || !inst->site || arg.getOwner() != &inst->func.getBody().front()) return Value();
        cir::CallOp site = inst->site;
        unsigned idx = arg.getArgNumber();
        if (getSemanticKind(lookupCallee(site)) == SemanticOpKind::ThreadSpawn) idx += spawnFirstArgOperand(site);
        if (idx >= site.getNumOperands()) return Value();
        t = traceToRoot(site.getOperand(idx));
        inst = inst->parent;
    }
    return Value();
}

std::optional<AbstractQueue> QueueOwnershipAnalysisPass::memberOf(Value handle, Instance *inst, Value *base,
                                                                  Instance **baseInst) {
    Instance *ctx = inst;
    Value t = throughParameters(traceToRoot(handle), ctx);
    auto gm = t ? t.getDefiningOp<cir::GetMemberOp>() : cir::GetMemberOp();
    if (!gm) return std::nullopt;
    if (!layout) layout.emplace(module);
    AbstractQueue a{Type(), 0, gm.getName().str()};
    while (gm) {
        auto pt = dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto rec = pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
        if (!rec || rec.isIncomplete()) return std::nullopt;
        a.offset += rec.getElementOffset(*layout, gm.getIndex());
        a.record = rec;
        t = traceToRoot(gm.getAddr());
        gm = t.getDefiningOp<cir::GetMemberOp>();
    }
    if (base) *base = t;
    if (baseInst) *baseInst = ctx;
    return a;
}

// How many bytes into the object `this` of `f` points to the object a
// handle in f names: member steps from f's first parameter, read through
// its slot. None when the handle is anything else.
static std::optional<uint64_t> offsetFromThis(Value handle, cir::FuncOp f, const DataLayout &layout) {
    uint64_t offset = 0;
    Value t = traceToRoot(handle);
    for (unsigned steps = 0; steps < 16; ++steps) {
        auto gm = t.getDefiningOp<cir::GetMemberOp>();
        if (!gm) break;
        auto pt = dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto rec = pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
        if (!rec || rec.isIncomplete()) return std::nullopt;
        offset += rec.getElementOffset(layout, gm.getIndex());
        t = traceToRoot(gm.getAddr());
    }
    auto arg = dyn_cast<BlockArgument>(t);
    if (!arg || arg.getArgNumber() != 0 || f.getBody().empty() || arg.getOwner() != &f.getBody().front())
        return std::nullopt;
    return offset;
}

bool QueueOwnershipAnalysisPass::ctorBuildsAt(Operation *ctor, cir::FuncOp holderFn, uint64_t offset) {
    auto call = dyn_cast<cir::CallOp>(ctor);
    if (!call || call.getNumOperands() == 0) return false;
    auto inner = ctor->getParentOfType<cir::FuncOp>();
    std::optional<uint64_t> in = offsetFromThis(call.getOperand(0), inner, *layout);
    if (!in) return false;
    if (inner == holderFn) return *in == offset;
    // One call down: the holder calls the function that builds the queue
    // once, on a member of its own object, and that function builds it
    // on a member of the object it is handed (spdlog's pool and the queue
    // object it holds, whose constructor builds the lifted queue).
    cir::CallOp only;
    unsigned n = 0;
    holderFn.walk([&](cir::CallOp c) {
        if (lookupCallee(c) == inner) { only = c; ++n; }
    });
    if (n != 1 || only.getNumOperands() == 0) return false;
    std::optional<uint64_t> out = offsetFromThis(only.getOperand(0), holderFn, *layout);
    return out && *out + *in == offset;
}

bool QueueOwnershipAnalysisPass::ctorRunBy(Operation *ctor, const Instance *holder) {
    const Instance *ci = ctorOpInst.lookup(ctor);
    if (!ci || ci == kAmbiguous || !holder || holder == kAmbiguous) return false;
    if (ci == holder) return true;
    if (ci->parent != holder || !ci->site) return false;
    cir::CallOp only;
    unsigned n = 0;
    cir::FuncOp(holder->func).walk([&](cir::CallOp c) {
        if (lookupCallee(c) == ci->func) { only = c; ++n; }
    });
    return n == 1 && only == ci->site;
}

bool QueueOwnershipAnalysisPass::sameObject(Operation *op, Instance *inst, const Instance *holder, Operation *ctor) {
    if (!holder || holder == kAmbiguous) return false;
    Value base;
    Instance *at = nullptr;
    std::optional<AbstractQueue> m = memberOf(queueOf(op), inst, &base, &at);
    if (!m) return false;
    // The base is `this` of some method, handed down the chain from the
    // closure that captured it, through the members of the objects on the
    // way: spdlog's worker pops `this->q_.q_`, the queue object's member
    // of the pool's member, one method of each.
    uint64_t offset = m->offset;
    for (unsigned hops = 0; hops < 16; ++hops) {
        base = throughParameters(base, at);
        auto gm = base ? base.getDefiningOp<cir::GetMemberOp>() : cir::GetMemberOp();
        if (!gm) break;
        auto pt = dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto rec = pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
        if (!rec || rec.isIncomplete()) return false;
        offset += rec.getElementOffset(*layout, gm.getIndex());
        base = traceToRoot(gm.getAddr());
    }
    auto ld = base ? base.getDefiningOp<cir::LoadOp>() : cir::LoadOp();
    if (!ld) return false;
    // ... and the constructor run by the holder builds that member of
    // the holder's object, not another object's.
    if (!ctorBuildsAt(ctor, holder->func, offset)) return false;
    // A constructor runs once per object, so the queue it builds is built
    // once under the threads its loop starts, however many objects there
    // are. Any other holder may run twice on one object, building the
    // queue again under the first run's threads: the queue's constructor
    // must then have run once in the whole walk, in that holder.
    if (!cir::FuncOp(holder->func).isCxxConstructor() && !ctorRunBy(ctor, holder)) return false;
    auto gm = traceToLocalRoot(ld.getAddr()).getDefiningOp<cir::GetMemberOp>();
    if (!gm) return false;
    auto pt = dyn_cast<cir::PointerType>(gm.getAddr().getType());
    auto rec = pt ? dyn_cast<cir::RecordType>(pt.getPointee()) : cir::RecordType();
    if (!rec || rec.isIncomplete()) return false;
    const std::pair<Type, unsigned> field{rec, gm.getIndex()};
    auto it = captureStores.find(field);
    if (it == captureStores.end()) {
        llvm::SmallVector<cir::StoreOp, 2> stores;
        bool listed = true;
        ModuleOp m = module;
        m.walk([&](cir::GetMemberOp g) {
            if (!listed) return;
            auto p = dyn_cast<cir::PointerType>(g.getAddr().getType());
            if (!p || p.getPointee() != rec || g.getIndex() != gm.getIndex()) return;
            for (Operation *u : g->getUsers()) {
                if (isa<cir::LoadOp>(u)) continue;
                if (auto st = dyn_cast<cir::StoreOp>(u); st && st.getAddr() == g.getResult()) {
                    stores.push_back(st);
                    continue;
                }
                listed = false;   // the capture's address goes elsewhere
            }
        });
        if (!listed) stores.clear();
        it = captureStores.try_emplace(field, std::move(stores)).first;
    }
    if (it->second.empty()) return false;
    cir::FuncOp holderFn = holder->func;
    for (cir::StoreOp st : it->second) {
        Value v = traceToRoot(st.getValue());
        // A closure that owns something is moved into the thread's state
        // field by field: the capture is stored from the same capture of
        // another closure, which holds a value already listed here.
        if (auto ld = v.getDefiningOp<cir::LoadOp>()) {
            auto from = traceToLocalRoot(ld.getAddr()).getDefiningOp<cir::GetMemberOp>();
            auto fp = from ? dyn_cast<cir::PointerType>(from.getAddr().getType()) : cir::PointerType();
            if (fp && fp.getPointee() == rec && from.getIndex() == gm.getIndex()) continue;
            return false;
        }
        auto arg = dyn_cast<BlockArgument>(v);
        if (!arg || arg.getArgNumber() != 0 || arg.getOwner()->getParentOp() != holderFn.getOperation())
            return false;
    }
    return true;
}

std::optional<Key> QueueOwnershipAnalysisPass::abstractKey(Operation *op, Instance *inst) {
    std::optional<AbstractQueue> m = memberOf(queueOf(op), inst);
    if (!m) return std::nullopt;
    auto it = memberCtors.find({m->record, m->offset});
    if (it == memberCtors.end() || it->second.size() != 1) return std::nullopt;
    Operation *ctor = it->second.front();
    auto built = dyn_cast<cir::PointerType>(cast<cir::CallOp>(ctor).getOperand(0).getType());
    if (!built || built.getPointee() != queueObjectTypeOfOp(op)) return std::nullopt;
    const Key k{ctor, kAbstractOffset};
    if (abstractKeys.try_emplace(k, *m).second) {
        keyType[k] = built.getPointee();
        keyCtors[k].insert(ctor);
        ctorKeys[ctor].insert(k);
    }
    return k;
}

Operation *QueueOwnershipAnalysisPass::carrierOf(const Key &k, const char *&why) const {
    // An abstract queue is the one its constructor call builds, by
    // construction: every object it builds is among those it stands for.
    if (abstractKeys.count(k)) return k.first;
    auto it = keyCtors.find(k);
    if (it == keyCtors.end() || it->second.empty()) { why = "no constructor call is seen to build it"; return nullptr; }
    if (it->second.size() != 1) { why = "more than one constructor call may build it"; return nullptr; }
    Operation *c = it->second.front();
    if (ctorUnplaced.contains(c)) { why = "its constructor call also builds an object the analysis cannot name"; return nullptr; }
    if (ctorKeys.lookup(c).size() != 1) { why = "its constructor call also builds other queues"; return nullptr; }
    return c;
}

llvm::StringRef QueueOwnershipAnalysisPass::pointerNaming(Operation *allocation) const {
    if (!pointerNames) {
        pointerNames.emplace();
        llvm::DenseMap<llvm::StringRef, llvm::SmallVector<cir::StoreOp, 1>> storesOf;
        llvm::DenseSet<llvm::StringRef> escaped;
        ModuleOp m = module;
        m.walk([&](cir::GetGlobalOp g) {
            for (Operation *u : g.getResult().getUsers()) {
                if (auto st = dyn_cast<cir::StoreOp>(u); st && st.getAddr() == g.getResult())
                    storesOf[g.getName()].push_back(st);
                else if (!isa<cir::LoadOp>(u))
                    escaped.insert(g.getName());
            }
        });
        for (auto &[name, stores] : storesOf) {
            if (stores.size() != 1 || escaped.contains(name)) continue;
            if (Operation *src = traceToRoot(stores.front().getValue()).getDefiningOp())
                if (isa<cir::CallOp>(src)) (*pointerNames)[src] = name;
        }
    }
    return pointerNames->lookup(allocation);
}

std::string QueueOwnershipAnalysisPass::labelOf(const Key &k, bool whole) const {
    Operation *root = k.first;
    if (auto it = abstractKeys.find(k); it != abstractKeys.end()) {
        auto rec = cast<cir::RecordType>(it->second.record);
        const std::string name = rec.getName() ? rec.getName().getValue().str() : "an unnamed record";
        return it->second.member + " in any " + name;
    }
    std::string base;
    if (auto g = dyn_cast<cir::GlobalOp>(root)) base = ("@" + g.getSymName()).str();
    else if (auto a = dyn_cast<cir::AllocaOp>(root)) base = ("%" + a.getName()).str();
    else if (llvm::StringRef name = pointerNaming(root); !name.empty()) base = ("*@" + name).str();
    else {
        // ClangIR gives an allocation the location of its function; the
        // constructor's is the new expression's.
        Location at = root->getLoc();
        if (auto it = keyCtors.find(k); it != keyCtors.end() && !it->second.empty())
            at = it->second.front()->getLoc();
        base = "the heap object made at " + whereOf(at, /*fileOnly=*/true);
    }
    if (whole) return base;
    // Every element of an array, written as the array indexed by any index.
    if (k.second == kElementsOffset) return base + "[*]";
    // The member's name, from the address its constructor is handed.
    std::string member;
    if (auto it = keyCtors.find(k); it != keyCtors.end())
        for (Operation *c : it->second)
            if (auto gm = cast<cir::CallOp>(c).getOperand(0).getDefiningOp<cir::GetMemberOp>())
                member = gm.getName().str();
    if (isa<cir::CallOp>(root))
        return member.empty() ? (k.second ? base + ", at offset " + std::to_string(k.second) : base)
                              : member + " in " + base;
    return member.empty() ? base + "+" + std::to_string(k.second) : base + "." + member;
}

// An integer the program fixes before it runs: a constant, an or of such,
// through integral casts and a slot stored once. DPDK's flags are spelled
// `RING_F_SP_ENQ | RING_F_SC_DEQ`, and often kept in a local first.
static std::optional<int64_t> constantInteger(Value v, unsigned depth = 0) {
    if (!v || depth > 8) return std::nullopt;
    v = traceToRoot(v);
    if (auto c = v.getDefiningOp<cir::ConstantOp>())
        if (auto i = dyn_cast<cir::IntAttr>(c.getValue())) return i.getSInt();
    if (auto c = v.getDefiningOp<cir::CastOp>()) return constantInteger(c.getSrc(), depth + 1);
    if (auto o = v.getDefiningOp<cir::OrOp>()) {
        auto l = constantInteger(o.getLhs(), depth + 1), r = constantInteger(o.getRhs(), depth + 1);
        if (l && r) return *l | *r;
    }
    return std::nullopt;
}

// A null pointer the program writes: `NULL`, `0`.
static bool isNullPointer(Value v) {
    if (!v) return false;
    v = traceToRoot(v);
    if (auto c = v.getDefiningOp<cir::ConstantOp>()) {
        if (auto p = dyn_cast<cir::ConstPtrAttr>(c.getValue())) return p.isNullValue();
        if (auto i = dyn_cast<cir::IntAttr>(c.getValue())) return i.isNullValue();
    }
    if (auto c = v.getDefiningOp<cir::CastOp>()) return isNullPointer(c.getSrc());
    return false;
}

// A string the program fixes before it runs: a literal, through the
// array's decay and a slot stored once.
static std::optional<std::string> constantString(Value v) {
    if (!v) return std::nullopt;
    v = traceToRoot(v);
    auto gg = v.getDefiningOp<cir::GetGlobalOp>();
    auto g = gg ? symbolFrom<cir::GlobalOp>(gg, gg.getNameAttr()) : cir::GlobalOp();
    if (!g || !g.getConstant() || !g.getInitialValue()) return std::nullopt;
    auto arr = dyn_cast<cir::ConstArrayAttr>(*g.getInitialValue());
    auto str = arr ? dyn_cast<StringAttr>(arr.getElts()) : StringAttr();
    if (!str) return std::nullopt;
    return str.getValue().split('\0').first.str();
}

// The sides a mempool's ops name single (1: one producer, 2: one
// consumer): DPDK's ring driver registers the four ring_{sp,mp}_{sc,mc};
// every other ops it ships -- ring_mt_rts, ring_mt_hts, stack, lf_stack,
// bucket, the hardware pools -- takes any number on both sides.
static int64_t opsBits(llvm::StringRef ops) {
    if (ops == "ring_sp_sc") return 3;
    if (ops == "ring_sp_mc") return 1;
    if (ops == "ring_mp_sc") return 2;
    return 0;
}

// Whether a pool may hold mbufs, so that a free whose pool is not named
// may put into it: one made by rte_pktmbuf_pool_create and its forms, or
// by rte_mempool_create_empty, whose objects the program sets up later;
// one made by rte_mempool_create only when it is handed an initialiser
// (rte_pktmbuf_pool_init, rte_pktmbuf_init, or any of the program's,
// which may call them). A pool made with neither holds what the program
// puts there.
static bool mayHoldMbufs(cir::CallOp create) {
    cir::FuncOp f = lookupCallee(create);
    if (!f || f.getSymName() != "rte_mempool_create") return true;
    // rte_mempool_create(name, n, elt_size, cache_size, private_data_size,
    //   mp_init, mp_init_arg, obj_init, obj_init_arg, socket_id, flags)
    const unsigned k = firstRealOperand(create);
    for (unsigned i : {5u, 7u})
        if (k + i >= create.getNumOperands() || !isNullPointer(create.getOperand(k + i))) return true;
    return false;
}

// Whether a function's first argument is the hidden return slot.
static bool firstArgIsSret(cir::FuncOp f) {
    auto attrs = f.getArgAttrsAttr();
    if (!attrs || attrs.empty()) return false;
    auto d = dyn_cast<DictionaryAttr>(attrs[0]);
    return d && d.get("llvm.sret");
}

// What a modelled library queue's creation declares, as written. An
// rte_ring's flags (RING_F_SP_ENQ 0x1, RING_F_SC_DEQ 0x2, rte_ring_core.h)
// at rte_ring_create, rte_ring_create_elem or rte_ring_init. A mempool's
// ops: named by rte_mempool_set_ops_byname, which replaces whatever its
// creation chose, or by rte_pktmbuf_pool_create_by_ops; else picked from
// its flags (RTE_MEMPOOL_F_SP_PUT 0x4, RTE_MEMPOOL_F_SC_GET 0x8,
// rte_mempool.h; MEMPOOL_F_SP_PUT and MEMPOOL_F_SC_GET before DPDK 21.11,
// the same values) by rte_mempool_create and rte_mempool_create_empty; and
// for rte_pktmbuf_pool_create, or a null ops name, the default ops, which
// the program does not choose and which declare nothing single. Flags or
// ops computed at run time, given differently by two creations or two
// settings, or never seen because the creation is out of sight are not
// known.
QueueOwnershipAnalysisPass::WrittenDeclaration
QueueOwnershipAnalysisPass::writtenDeclaration(llvm::ArrayRef<cir::CallOp> ctors) {
    WrittenDeclaration w;
    const bool pool = !ctors.empty() && libraryCall(ctors.front()).kind == LibraryQueueKind::Mempool;
    llvm::SmallVector<cir::CallOp, 2> deciding;
    if (pool)
        for (cir::CallOp c : ctors)
            if (LibraryQueueCall l = libraryCall(c); l.role == LibraryQueueRole::Construct && l.opsOperand)
                deciding.push_back(c);
    const bool setByName = !deciding.empty();
    // Only a creation, or a call that sets flags: populating a pool built
    // elsewhere declares nothing.
    if (!setByName)
        for (cir::CallOp c : ctors)
            if (LibraryQueueCall l = libraryCall(c);
                l.role == LibraryQueueRole::Create || l.flagsOperand || l.opsOperand)
                deciding.push_back(c);
    if (deciding.empty()) {
        w.unknown = "its creation is not in this translation unit, so its flags are not known";
        return w;
    }
    for (cir::CallOp c : deciding) {
        LibraryQueueCall l = libraryCall(c);
        auto operand = [&](std::optional<unsigned> i) {
            return i && *i < c.getNumOperands() ? c.getOperand(*i) : Value();
        };
        int64_t bits = 0;
        std::string text;
        // The default ops, for a pool whose creation names none: the
        // program may have set them.
        const bool defaultOps = pool && l.role == LibraryQueueRole::Create && !l.flagsOperand &&
                                (!l.opsOperand || isNullPointer(operand(l.opsOperand)));
        if (defaultOps)
            if (Operation *set = defaultOpsSetter()) {
                w.unknown = ("its ops are the default ops, which " +
                             lookupCallee(cast<cir::CallOp>(set)).getSymName() + " sets at " +
                             whereOf(set->getLoc(), /*fileOnly=*/true))
                                .str();
                return w;
            }
        if (l.opsOperand) {
            Value v = operand(l.opsOperand);
            if (!isNullPointer(v)) {
                std::optional<std::string> ops = constantString(v);
                if (!ops) {
                    w.unknown = "its ops are chosen at run time";
                    return w;
                }
                bits = opsBits(*ops);
                text = "by its ops \"" + *ops + "\"";
            }
        } else if (l.flagsOperand) {
            std::optional<int64_t> f = constantInteger(operand(l.flagsOperand));
            if (!f) {
                w.unknown = "its flags are computed at run time";
                return w;
            }
            bits = pool ? ((*f & 4) ? 1 : 0) | ((*f & 8) ? 2 : 0) : (*f & 3);
            const char *sp = pool ? "RTE_MEMPOOL_F_SP_PUT" : "RING_F_SP_ENQ";
            const char *sc = pool ? "RTE_MEMPOOL_F_SC_GET" : "RING_F_SC_DEQ";
            text = "by its flags ";
            if (bits & 1) text += sp;
            if (bits == 3) text += " | ";
            if (bits & 2) text += sc;
        }
        if (w.bits && *w.bits != bits) {
            w.unknown = setByName ? "it is given different ops" : "its creations give it different flags";
            return w;
        }
        w.bits = bits;
        if (w.text.empty()) w.text = text;
    }
    return w;
}

// What a modelled library queue declares. A class declares one thread on
// each side through its type, whether its constructor is in sight or only
// its pushes and pops are. An rte_ring declares a side single through an
// rte_ring_sp_* or rte_ring_sc_* call on that side, and an rte_ring or a
// mempool through what its creation writes (writtenDeclaration) when some
// call on that side follows it or when no call on that side is seen at
// all: a side reached only by rte_ring_mp_* or rte_ring_mc_* calls is many
// whatever the flags say. The declaration is reported as written, with
// what qualifies it on each side. One that is not known leaves such a side
// unknown.
QueueOwnershipAnalysisPass::LibraryDeclaration
QueueOwnershipAnalysisPass::libraryDeclared(llvm::ArrayRef<cir::CallOp> ctors, const RootInfo &info) {
    LibraryDeclaration d;
    auto syncOf = [this](Operation *op) { return libraryOp(op).sync; };
    auto byTypeCall = [&](Operation *op) {
        auto call = dyn_cast<cir::CallOp>(op);
        return call && libraryCall(call).sync == LibraryQueueSync::ByType;
    };
    auto byTypeAccess = [&](const Access &a) { return byTypeCall(a.op); };
    const bool byType = llvm::any_of(ctors, [&](cir::CallOp c) { return byTypeCall(c.getOperation()); }) ||
                        llvm::any_of(info.producers.accesses, byTypeAccess) ||
                        llvm::any_of(info.consumers.accesses, byTypeAccess);
    if (byType) {
        d.producers = d.consumers = Declared::One;
        d.how = "by its type";
        // A class the user named may declare one side only.
        auto sides = [&](Operation *op) {
            auto call = dyn_cast<cir::CallOp>(op);
            const LibraryQueueCall c = call ? libraryCall(call) : LibraryQueueCall();
            if (c.manyProducers) d.producers = Declared::Many;
            if (c.manyConsumers) d.consumers = Declared::Many;
        };
        for (cir::CallOp c : ctors) sides(c);
        for (const Access &a : info.producers.accesses) sides(a.op);
        for (const Access &a : info.consumers.accesses) sides(a.op);
        return d;
    }
    const WrittenDeclaration w = writtenDeclaration(ctors);
    d.unknown = w.unknown;
    // The declaration as written, then what qualifies it on a side, then
    // the calls that declare a side single themselves.
    const bool known = d.unknown.empty() && w.bits;
    std::string byFlags, byCalls;
    if (known && (*w.bits & 3)) byFlags = w.text;
    for (auto [side, out, bit, name] : {std::tuple{&info.producers, &d.producers, int64_t(1), "producer"},
                                        std::tuple{&info.consumers, &d.consumers, int64_t(2), "consumer"}}) {
        const Access *single = nullptr;
        bool followsFlags = false;
        for (const Access &a : side->accesses) {
            const LibraryQueueSync sync = syncOf(a.op);
            if (sync == LibraryQueueSync::Single && !single) single = &a;
            if (sync == LibraryQueueSync::ByFlags) followsFlags = true;
        }
        const bool flagged = known && (*w.bits & bit);
        if (single) {
            *out = Declared::One;
            auto call = cast<cir::CallOp>(single->op);
            if (!byCalls.empty()) byCalls += ", and ";
            byCalls += ("by " + lookupCallee(call).getSymName() + " at " +
                        whereOf(call.getLoc(), /*fileOnly=*/true)).str();
        } else if (followsFlags || side->accesses.empty()) {
            if (!d.unknown.empty()) *out = Declared::Unknown;
            else if (flagged) {
                *out = Declared::One;
                if (side->accesses.empty()) byFlags += std::string("; no ") + name + " access seen";
            }
        } else if (flagged) {
            byFlags += std::string("; its ") + name + "s call the explicit multi-thread form, which the flag does not bind";
        }
    }
    d.how = byFlags;
    if (!byCalls.empty()) d.how += d.how.empty() ? byCalls : ", and " + byCalls;
    return d;
}

std::string QueueOwnershipAnalysisPass::openWhy(Type t) {
    auto [it, fresh] = openWhyCache.try_emplace(t);
    if (!fresh) return it->second;
    std::string why;
    const bool ring = isRecordNamed(t, "rte_ring"), pool = isRecordNamed(t, "rte_mempool");
    // A pointer to a queue of this type, or to one (an array of rings).
    auto pointsToQueue = [&](Type ty) {
        auto p = dyn_cast<cir::PointerType>(ty);
        if (!p) return false;
        if (p.getPointee() == t) return true;
        auto pp = dyn_cast<cir::PointerType>(p.getPointee());
        return pp && pp.getPointee() == t;
    };
    // A record with such a pointer among its members, directly, in an
    // array member, or in a record held by value at any depth: a structure
    // of parameters naming a ring, or DPDK's per-lcore configuration with
    // its array of rings. Records cannot hold themselves by value, so the
    // descent ends; `seen` only spares repeated work.
    llvm::DenseSet<Type> seen;
    std::function<bool(Type)> holdsQueue = [&](Type ty) {
        while (auto arr = dyn_cast_or_null<cir::ArrayType>(ty)) ty = arr.getElementType();
        if (pointsToQueue(ty)) return true;
        auto rec = dyn_cast_or_null<cir::RecordType>(ty);
        if (!rec || rec.isIncomplete() || !seen.insert(rec).second) return false;
        return llvm::any_of(rec.getMembers(), [&](Type m) { return holdsQueue(m); });
    };
    // What an operand hands over, seen through the casts to void * it
    // went through: (void *)ring is a ring, (void *)&conf a structure.
    auto reaches = [&](Value v) {
        for (Type ty : {v.getType(), traceToLocalRoot(v).getType()}) {
            auto p = dyn_cast<cir::PointerType>(ty);
            if (pointsToQueue(ty) || (p && holdsQueue(p.getPointee()))) return true;
        }
        return false;
    };
    // Whether a pointer to a queue of this type is stored into a member of
    // some record, or into an element of an array member: then a void *
    // handed to code out of sight may hold it.
    bool storedInRecord = false;
    module.walk([&](cir::StoreOp st) {
        if (!pointsToQueue(st.getValue().getType())) return WalkResult::advance();
        Value a = traceToLocalRoot(st.getAddr());
        for (unsigned depth = 0; depth < 8; ++depth) {
            if (auto ps = a.getDefiningOp<cir::PtrStrideOp>()) a = traceToLocalRoot(ps.getBase());
            else if (auto ge = a.getDefiningOp<cir::GetElementOp>()) a = traceToLocalRoot(ge.getBase());
            else break;
        }
        if (a.getDefiningOp<cir::GetMemberOp>()) {
            storedInRecord = true;
            return WalkResult::interrupt();
        }
        return WalkResult::advance();
    });
    auto isVoidPointer = [](Type ty) {
        auto p = dyn_cast<cir::PointerType>(ty);
        return p && isa<cir::VoidType>(p.getPointee());
    };
    // A pool's mbufs handed to code out of sight -- a driver's burst
    // function, called through a pointer by rte_eth_tx_burst -- may be
    // freed or refilled there, on the thread that hands them over.
    auto handsMbufs = [&](cir::CallOp call) {
        return pool && llvm::any_of(call.getArgOperands(), [](Value v) { return isMbufPointer(v.getType()); });
    };
    module.walk([&](cir::CallOp call) {
        if (!why.empty()) return WalkResult::interrupt();
        if (auto f = call->getParentOfType<cir::FuncOp>(); f && isLibraryFunction(f))
            return WalkResult::advance();
        cir::FuncOp callee = lookupCallee(call);
        if (!callee) {
            if (call.isIndirect() && handsMbufs(call)) {
                auto in = call->getParentOfType<cir::FuncOp>();
                why = "mbufs are handed to a call through a pointer in " +
                      (in ? llvm::demangle(in.getSymName().str()) : std::string("the program")) +
                      ", which may free them or take more from a pool";
            }
            return WalkResult::advance();
        }
        if (ring && callee.getSymName() == "rte_ring_lookup") {
            why = "rte_ring_lookup hands rings to code that finds them by name";
            return WalkResult::interrupt();
        }
        if (pool && callee.getSymName() == "rte_mempool_lookup") {
            why = "rte_mempool_lookup hands pools to code that finds them by name";
            return WalkResult::interrupt();
        }
        // A thread start's argument goes to an entry the walk follows.
        if (!callee.getBody().empty() || isLibraryFunction(callee) || isAllocator(callee) ||
            touchesOnlyItsArguments(callee) || isCQueueRuntime(callee) || callee.getSymName() == "free" ||
            getSemanticKind(callee) == SemanticOpKind::ThreadSpawn)
            return WalkResult::advance();
        if (llvm::any_of(call.getOperands(), reaches))
            why = ("it is handed to " + callee.getSymName() + ", whose body is not here").str();
        else if (handsMbufs(call))
            why = ("mbufs are handed to " + callee.getSymName() +
                   ", whose body is not here and may free them or take more from a pool")
                      .str();
        else if (storedInRecord &&
                 llvm::any_of(call.getOperands(), [&](Value v) { return isVoidPointer(v.getType()); }))
            why = ("it is kept in a structure, and " + callee.getSymName() +
                   ", whose body is not here, takes a void * that may hold one")
                      .str();
        return WalkResult::advance();
    });
    it = openWhyCache.find(t);
    it->second = why;
    return why;
}

void QueueOwnershipAnalysisPass::poisonAddressTakenLibraryOps() {
    // Every use of the function's symbol that is not a direct call takes
    // its address: a cir.get_global, a global's initialiser
    // (#cir.global_view), a member-function pointer (#cir.method, or the
    // __const. global holding one), a thread's entry. Uses inside the
    // library's own functions are the library's.
    module.walk([&](cir::FuncOp f) {
        LibraryQueueFunction l = libraryFunction(f);
        if (l.role != LibraryQueueRole::Push && l.role != LibraryQueueRole::Pop) return;
        std::optional<SymbolTable::UseRange> uses = SymbolTable::getSymbolUses(f, module);
        Operation *taken = nullptr;
        if (!uses) taken = f.getOperation();
        else
            for (const SymbolTable::SymbolUse &u : *uses) {
                Operation *user = u.getUser();
                if (auto call = dyn_cast<cir::CallOp>(user); call && !call.isIndirect()) continue;
                if (auto in = user->getParentOfType<cir::FuncOp>(); in && isLibraryFunction(in)) continue;
                taken = user;
                break;
            }
        if (!taken) return;
        const unsigned arg = (firstArgIsSret(f) ? 1 : 0) + l.queueArg;
        auto inputs = f.getFunctionType().getInputs();
        auto pt = arg < inputs.size() ? dyn_cast<cir::PointerType>(inputs[arg]) : cir::PointerType();
        // A free's queue is the pool its mbuf names.
        Type queueTy = !pt ? Type() : l.viaMbuf != MbufFree::None ? mbufPoolType(pt) : pt.getPointee();
        const std::string why = "the address of " + llvm::demangle(f.getSymName().str()) +
                                " is taken, and calls through it are not counted";
        if (!queueTy) globalPoison = true;
        else if (poisonedTypes.insert(queueTy).second) poisonWhy[queueTy] = why;
        taken->emitRemark() << "wtc: " << why << "; every queue of its type is now unknown";
        ++remarks;
    });
}

// The kinds that act on a queue; an operation's body is the operation, so
// what is inside one is counted where it is called.
static bool isShimQueueOp(SemanticOpKind k) {
    switch (k) {
    case SemanticOpKind::QueuePush:
    case SemanticOpKind::QueuePushWait:
    case SemanticOpKind::QueueTryPush:
    case SemanticOpKind::QueuePushOverrun:
    case SemanticOpKind::QueuePushBatch:
    case SemanticOpKind::QueuePopBatch:
    case SemanticOpKind::QueueTryPop:
    case SemanticOpKind::QueueTryPopInto:
    case SemanticOpKind::QueuePopWait:
    case SemanticOpKind::QueuePopWaitFor:
    case SemanticOpKind::QueueBatchBegin:
    case SemanticOpKind::QueuePushDeferred:
    case SemanticOpKind::QueueBatchEnd: return true;
    default: return false;
    }
}

void QueueOwnershipAnalysisPass::poisonAddressTakenShimOps() {
    // Every use of an operation's symbol that is neither a direct call nor
    // the operation the lift made of one (its fallback_impl): a pointer to
    // member kept, bound or handed to std::thread, std::mem_fn, std::bind.
    // @llvm.compiler.used, which [[gnu::used]] fills, calls nothing.
    llvm::DenseMap<llvm::StringRef, Operation *> taken;
    if (auto uses = SymbolTable::getSymbolUses(&module.getBodyRegion()))
        for (const SymbolTable::SymbolUse &u : *uses) {
            Operation *user = u.getUser();
            if (isa<WTCDialect>(user->getDialect())) continue;
            if (auto call = dyn_cast<cir::CallOp>(user); call && call.getCalleeAttr() == u.getSymbolRef()) continue;
            if (auto g = dyn_cast<cir::GlobalOp>(user); g && g.getSymName().starts_with("llvm.")) continue;
            taken.try_emplace(u.getSymbolRef().getRootReference().getValue(), user);
        }
    module.walk([&](cir::FuncOp f) {
        auto it = taken.find(f.getSymName());
        if (it == taken.end() || !isShimQueueOp(getSemanticKind(f))) return;
        const unsigned arg = firstArgIsSret(f) ? 1 : 0;
        auto inputs = f.getFunctionType().getInputs();
        auto pt = arg < inputs.size() ? dyn_cast<cir::PointerType>(inputs[arg]) : cir::PointerType();
        const std::string why = "the address of " + llvm::demangle(f.getSymName().str()) +
                                " is taken, and calls through it are not counted";
        if (!pt) globalPoison = true;
        else if (poisonedTypes.insert(pt.getPointee()).second) poisonWhy[pt.getPointee()] = why;
        it->second->emitRemark() << "wtc: " << why << "; every queue of its type is now unknown";
        ++remarks;
    });
}

void QueueOwnershipAnalysisPass::poisonUnreachedOps() {
    if (walk->capExceeded()) return;   // every queue is unknown already
    // The walk does not enter the body of an operation of the shim, which
    // copies, moves and destroys elements: what the element's own code does
    // to a queue there is on the thread of the operation, and counted
    // nowhere, whether or not the walk met the same function elsewhere.
    llvm::SetVector<Operation *> inside;
    auto enter = [&](cir::FuncOp f) { if (f && !f.getBody().empty()) inside.insert(f.getOperation()); };
    module.walk([&](Operation *op) {
        if (isa<WTCDialect>(op->getDialect()))
            if (auto impl = op->getAttrOfType<FlatSymbolRefAttr>("fallback_impl"))
                enter(symbolIn<cir::FuncOp>(module, impl.getValue()));
    });
    for (size_t i = 0; i < inside.size(); ++i) {
        auto f = cast<cir::FuncOp>(inside[i]);
        f.walk([&](cir::CallOp call) { enter(lookupCallee(call)); });
        if (getSemanticKind(f) != SemanticOpKind::Unknown) continue;
        f.walk([&](Operation *op) {
            if (isQueueOp(op) && !inLibraryBody(op))
                poison(op, llvm::demangle(f.getSymName().str()) +
                               " runs inside a queue operation, on threads that are not counted");
        });
    }
    llvm::SmallVector<std::pair<Operation *, cir::FuncOp>, 8> unreached;
    module.walk([&](cir::FuncOp f) {
        if (f.getBody().empty() || !walk->instancesOf(f).empty()) return;
        if (getSemanticKind(f) != SemanticOpKind::Unknown) return;   // counted where it is called
        f.walk([&](Operation *op) {
            if (isQueueOp(op) && !inLibraryBody(op)) unreached.push_back({op, f});
        });
    });
    if (unreached.empty()) return;
    // The walk is no proof that a function never runs: a call it does not
    // follow -- an element's copy constructor inside the shim's push, a
    // destructor the loader runs -- may reach it. It is dead only when no
    // chain of symbol uses leads to it from what runs or is seen from
    // outside: the functions the walk reached, main, everything another
    // unit or the loader may run, and every global but the module's own.
    llvm::DenseMap<llvm::StringRef, llvm::SmallVector<llvm::StringRef, 4>> names;
    llvm::DenseSet<llvm::StringRef> live;
    llvm::SmallVector<llvm::StringRef, 64> work;
    auto mark = [&](llvm::StringRef n) { if (live.insert(n).second) work.push_back(n); };
    for (Operation &top : module.getBody()->getOperations()) {
        auto f = dyn_cast<cir::FuncOp>(top);
        auto g = dyn_cast<cir::GlobalOp>(top);
        if (g && g.getSymName().starts_with("llvm.")) continue;
        const llvm::StringRef name = f ? f.getSymName() : g ? g.getSymName() : llvm::StringRef();
        top.walk([&](Operation *op) {
            for (NamedAttribute a : op->getAttrs())
                a.getValue().walk([&](SymbolRefAttr s) {
                    const llvm::StringRef to = s.getRootReference().getValue();
                    if (name.empty()) mark(to);
                    else names[name].push_back(to);
                });
        });
        auto own = [](cir::GlobalLinkageKind l) {
            return l == cir::GlobalLinkageKind::InternalLinkage || l == cir::GlobalLinkageKind::PrivateLinkage;
        };
        if (f && !f.getBody().empty() &&
            ((!own(f.getLinkage()) && !walk->isDead(f)) || f.getGlobalCtorPriority() || f.getGlobalDtorPriority() ||
             !walk->instancesOf(f).empty()))
            mark(name);
        if (g && !own(g.getLinkage())) mark(name);
    }
    while (!work.empty()) {
        auto it = names.find(work.pop_back_val());
        if (it == names.end()) continue;
        for (llvm::StringRef n : llvm::SmallVector<llvm::StringRef, 4>(it->second)) mark(n);
    }
    for (auto &[op, f] : unreached)
        if (live.contains(cir::FuncOp(f).getSymName()))
            poison(op, "no thread the analysis follows runs " + llvm::demangle(cir::FuncOp(f).getSymName().str()) +
                           ", and something may");
}

bool QueueOwnershipAnalysisPass::namedByAnotherName(Operation *symbol) {
    auto f = dyn_cast<cir::FuncOp>(symbol);
    if (!f || namedElsewhere.empty()) return false;
    if (!otherNamesRead) {
        otherNamesRead = true;
        for (cir::FuncOp alias : module.getOps<cir::FuncOp>())
            if (alias.getAliasee() && namedElsewhere.contains(alias.getSymName()))
                if (cir::FuncOp to = throughAliases(module, alias); to && to != alias)
                    namedByOtherName.insert(to.getOperation());
        for (const auto &n : namedElsewhere) {
            llvm::ItaniumPartialDemangler d;
            const std::string mangled = mangledName(n.getKey());
            if (!d.partialDemangle(mangled.c_str()) && d.isCtorOrDtor()) namedStructors.insert(llvm::demangle(mangled));
        }
    }
    if (namedByOtherName.contains(symbol)) return true;
    return (f.isCxxConstructor() || f.isCxxDestructor()) &&
           namedStructors.contains(llvm::demangle(mangledName(f.getSymName())));
}

void QueueOwnershipAnalysisPass::markSharedCopies() {
    RuntimeFiles runtime;
    // Of an inline function or a template instance the linker keeps one copy
    // for all files, and what it builds, a local variable included, may be
    // filled by whatever its caller hands it. One only this file defines is
    // called from elsewhere on threads that are counted, and what it builds
    // and hands out escapes; but a queue it builds in an object it is handed
    // is its caller's. So is one built by a function it calls: the marks
    // are a fixed point over the calls.
    struct Builder {
        bool builds = false;   // builds a queue, or calls one that does for its caller
        bool handed = false;   // in an object that is not its own
        bool counts = false;   // starts threads a run-time choice counts
        bool visible = false, weak = false, taken = false;
        bool shared = false;
    };
    llvm::MapVector<Operation *, Builder> all;
    for (cir::FuncOp f : module.getOps<cir::FuncOp>()) {
        if (f.getBody().empty()) continue;
        Builder &b = all[f.getOperation()];
        b.visible = visibleElsewhere(f);
        b.weak = cir::isWeakForLinker(f.getLinkage());
        if (b.visible && f.getSymName() != "main" && !systemCode(f.getLoc()) && !runtime.contains(f))
            f->setAttr(kCalledElsewhereAttrName, UnitAttr::get(&getContext()));
    }
    if (auto uses = SymbolTable::getSymbolUses(&module.getBodyRegion()))
        for (const SymbolTable::SymbolUse &u : *uses) {
            if (isa<cir::CallOp, cir::FuncOp>(u.getUser())) continue;
            auto f = symbolIn<cir::FuncOp>(module, u.getSymbolRef().getRootReference());
            if (f) f = throughAliases(module, f);
            if (f && all.contains(f.getOperation())) all[f.getOperation()].taken = true;
        }
    // Whether each object a call is handed is one its function made and
    // does not return.
    auto ownObjects = [&](cir::CallOp call) {
        return llvm::all_of(call.getArgOperands(), [&](Value v) {
            if (!isa<cir::PointerType>(v.getType())) return true;
            Operation *root = traceToRoot(v).getDefiningOp();
            if (auto a = dyn_cast_or_null<cir::AllocaOp>(root)) return a.getName() != "__retval";
            if (isa_and_nonnull<cir::GetGlobalOp, cir::ConstantOp>(root)) return true;
            auto made = dyn_cast_or_null<cir::CallOp>(root);
            cir::FuncOp by = made ? lookupCallee(made) : cir::FuncOp();
            return by && (by.getSymName().starts_with("_Znw") || by.getSymName().starts_with("_Zna"));
        });
    };
    struct Edge {
        Operation *from, *to;
        bool own;
    };
    llvm::SmallVector<Edge> edges;
    for (auto &[op, b] : all) {
        auto f = cast<cir::FuncOp>(op);
        f.walk([&, &b = b](Operation *in) {
            if (in->hasAttr(kSpawnLoopAttrName) || in->hasAttr(kSpawnViaAttrName)) b.counts = true;
            auto call = dyn_cast<cir::CallOp>(in);
            cir::FuncOp callee = call ? lookupCallee(call) : cir::FuncOp();
            if (!callee) return;
            if (getSemanticKind(callee) == SemanticOpKind::QueueConstruction) {
                auto keys = ctorKeys.find(in);
                const bool own = keys != ctorKeys.end() && !ctorUnplaced.contains(in) &&
                                 llvm::all_of(keys->second, [&](const Key &k) {
                                     return k.first != in && k.first->getParentOfType<cir::FuncOp>() == f;
                                 });
                b.builds = true;
                b.handed |= !own;
            } else if (all.contains(callee.getOperation())) {
                edges.push_back({f.getOperation(), callee.getOperation(), ownObjects(call)});
            }
        });
    }
    for (bool changed = true; changed;) {
        changed = false;
        auto set = [&](bool &flag, bool to) {
            if (to && !flag) flag = changed = true;
        };
        for (const Edge &e : edges) {
            Builder &from = all[e.from], &to = all[e.to];
            if (to.builds && (to.shared || to.handed)) {
                set(from.builds, true);
                set(from.handed, to.handed && !e.own);
            }
            set(to.shared, from.shared && to.handed && !e.own);
        }
        for (auto &[op, b] : all)
            set(b.shared, b.visible ? (b.weak && (b.builds || b.counts)) || (b.builds && b.handed)
                                    : b.handed && b.taken);
    }
    for (auto &[op, b] : all)
        if (b.shared) op->setAttr(kSharedCopyAttrName, UnitAttr::get(&getContext()));
}

bool QueueOwnershipAnalysisPass::visibleElsewhere(Operation *symbol, std::string *why) {
    std::optional<cir::GlobalLinkageKind> linkage;
    llvm::StringRef name;
    if (auto f = dyn_cast<cir::FuncOp>(symbol)) { linkage = f.getLinkage(); name = f.getSymName(); }
    else if (auto g = dyn_cast<cir::GlobalOp>(symbol)) { linkage = g.getLinkage(); name = g.getSymName(); }
    if (!linkage || *linkage == cir::GlobalLinkageKind::InternalLinkage ||
        *linkage == cir::GlobalLinkageKind::PrivateLinkage)
        return false;
    // A global only declared here is defined in another unit, which
    // names it by definition.
    if (auto g = dyn_cast<cir::GlobalOp>(symbol); g && g.isDeclaration()) {
        if (why) *why = "it is defined in another translation unit";
        return true;
    }
    if (openWorld) {
        if (why) *why = openWorldWhy;
        return true;
    }
    if (namedElsewhere.contains(name) || namedByAnotherName(symbol)) {
        if (why) *why = "another file of the program names it";
        return true;
    }
    return false;
}

std::optional<std::string> QueueOwnershipAnalysisPass::otherCode(bool callsOnly) {
    if (openWorld) return openWorldWhy;
    if (!callsOnly && !namedElsewhereFile.empty()) return std::string("other files are linked with it");
    // A library of the program's choice may load a plugin, however the
    // plugin then gets at a queue. Those of C and C++ load none (or none that
    // knows of queues: a character set, a name service) but by dlopen.
    if (!callsOnly && !otherLibraries.empty()) return "a library it is linked with may load code (" + otherLibraries + ")";
    RuntimeFiles runtime;
    std::string assembly;
    auto look = [&](Attribute a) { a.walk([&](StringAttr text) { assembly += text.getValue().str() + "\n"; }); };
    if (Attribute file = module->getAttr(cir::CIRDialect::getModuleLevelAsmAttrName())) look(file);
    module.walk([&](cir::InlineAsmOp op) { look(op.getAsmStringAttr()); });
    llvm::DenseSet<llvm::StringRef> used;
    if (auto uses = SymbolTable::getSymbolUses(&module.getBodyRegion()))
        for (const SymbolTable::SymbolUse &u : *uses) used.insert(u.getSymbolRef().getRootReference().getValue());
    for (Operation &top : module.getBody()->getOperations()) {
        auto f = dyn_cast<cir::FuncOp>(top);
        auto g = dyn_cast<cir::GlobalOp>(top);
        if (!f && !g) continue;
        const llvm::StringRef n = f ? f.getSymName() : g.getSymName();
        const bool here = f ? !f.getBody().empty() || bool(f.getAliasee()) : !g.isDeclaration();
        if (here && !assembly.empty() && assemblyNames(assembly, n)) return "assembly names " + n.str();
        // A weak definition is there for another file to replace.
        const bool missing = f ? (f.getBody().empty() && !f.getAliasee()) ||
                                     f.getLinkage() == cir::GlobalLinkageKind::WeakAnyLinkage
                               : g.isDeclaration();
        if (!missing || n.starts_with("llvm.") || !used.contains(n)) continue;
        if (n == "dlopen" || n == "dlmopen" || n == "dlsym" || n == "dlvsym") return n.str() + " loads code nobody sees";
        // The C++ ABI's data on a library's class or a built-in type.
        const bool abiData = n.starts_with("_ZTVN10__cxxabiv1") || n.starts_with("_ZTVSt") || n.starts_with("_ZTVNSt") ||
                             n.starts_with("_ZTISt") || n.starts_with("_ZTINSt") || n.starts_with("_ZTTSt") ||
                             n.starts_with("_ZTTNSt") || (n.starts_with("_ZTI") && n.size() <= 6);
        const bool librarys = f ? certainlyLibrary(f) || runtime.contains(f)
                                : abiData || n.starts_with("__") || systemCode(g.getLoc());
        if (callsOnly && (!otherLibraries.empty() || namedElsewhere.contains(n))) continue;
        if (!librarys) return "no file here defines " + llvm::demangle(n.str());
    }
    return std::nullopt;
}

void QueueOwnershipAnalysisPass::poisonEscapes() {
    if (walk->capExceeded()) return;   // every queue is unknown already
    // The shim's queue types that carry a verdict, and where a queue of each
    // is made and used; a library's queues are never rewritten, and their
    // verdicts say what may use them out of sight instead (openWhy).
    llvm::MapVector<Type, ObjectGroup> groups;
    llvm::DenseMap<Type, Operation *> at;
    for (auto &entry : roots) {
        const Key &k = entry.first;
        if (libraryKeys.contains(k)) continue;
        Type t = queueTypeOf(k);
        if (!t || poisonedTypes.contains(t)) continue;
        ObjectGroup &g = groups[t];
        at.try_emplace(t, k.first);
        // An abstract queue's root is the constructor call that builds it.
        if (k.second != kAbstractOffset) g.sites.push_back(k.first);
    }
    // With no other code of the program's, every operation on a queue is in
    // this module: a library has none, whatever address it holds. One the
    // walk could not place has made its type unknown already. When it placed
    // all of a type's on one queue, that queue's threads are all there are,
    // and nothing a library does with the address can add to them. With
    // several queues of the type an operation may be on another than the walk
    // says, if its handle comes back from a library.
    if (wholeProgram) {
        llvm::DenseMap<Type, unsigned> queuesOf;
        for (auto &entry : roots)
            if (!libraryKeys.contains(entry.first)) ++queuesOf[queueTypeOf(entry.first)];
        groups.remove_if([&](auto &g) { return queuesOf.lookup(g.first) == 1; });
    }
    if (groups.empty()) return;
    module.walk([&](Operation *op) {
        if (!isQueueOpOrConstructor(op) || inLibraryBody(op) || isLibraryCreate(op)) return;
        const bool builds = isQueueConstructor(op);
        Value handle = builds ? op->getOperand(0) : queueOf(op);
        auto pt = dyn_cast<cir::PointerType>(handle.getType());
        Type t = builds ? (pt ? pt.getPointee() : Type()) : queueObjectTypeOfOp(op);
        if (auto it = groups.find(t); it != groups.end()) it->second.handles.push_back(handle);
    });
    // Asked of the points-to sets (PointsTo.h), in which whatever is not
    // modelled is the outside's: a list of the ways out, which this was,
    // never ends -- a base class's pointer, a closure, a copied buffer, a
    // thrown pointer were each missing from it.
    for (auto &[t, group] : groups) {
        std::optional<std::string> why = pointsTo().named(group);
        if (!why) continue;
        poisonedTypes.insert(t);
        poisonWhy[t] = "it escapes this translation unit: " + *why;
        at[t]->emitRemark() << "wtc: a queue escapes this translation unit (" << *why
                            << "); every queue of its type is now unknown"
                            << (otherCodeWhy.empty() ? "" : "; it matters because " + otherCodeWhy);
        ++remarks;
    }
}

QueueOwnershipAnalysisPass::SideLocks QueueOwnershipAnalysisPass::locksOf(const SideInfo &side) {
    SideLocks out;
    if (!sections) sections = std::make_unique<CriticalSections>(module);
    std::optional<std::string> all;   // the mutex, by its place in the object that holds the queue
    bool one = true;
    for (const Access &a : side.accesses) {
        if (out.held.count(a.op)) continue;
        std::string &name = out.held[a.op];
        const CriticalSection *s = sections->enclosing(a.op);
        auto call = dyn_cast<cir::CallOp>(a.op);
        const LibraryQueueCall lib = call ? libraryCall(call) : LibraryQueueCall();
        if (!s || !lib) {
            one = false;
            continue;
        }
        // The mutex by its member's name.
        name = s->mutex.global.empty() ? std::string() : s->mutex.global;
        cir::FuncOp holder = s->f;
        holder.walk([&](cir::GetMemberOp gm) {
            if (!name.empty()) return;
            if (auto p = memberPathOf(gm.getResult()); p && *p == s->mutex) name = gm.getName().str();
        });
        if (name.empty()) name = s->mutex.str();
        // The same mutex for every operation on one queue: a global one, or
        // one at the same place in the object the queue is a member of.
        std::string key = s->mutex.global;
        if (key.empty()) {
            auto q = memberPathOf(call.getOperand(lib.queueOperand));
            if (!q || !q->sameRoot(s->mutex)) {
                one = false;
                continue;
            }
            // Of one class: places in two are not to be compared.
            llvm::raw_string_ostream(key) << s->mutex.root.getType();
            for (unsigned i : q->path) key += "." + std::to_string(i);
            key += "/";
            for (unsigned i : s->mutex.path) key += "." + std::to_string(i);
        } else if (!s->mutex.path.empty()) {
            for (unsigned i : s->mutex.path) key += "." + std::to_string(i);
        }
        if (all && *all != key) one = false;
        all = key;
    }
    if (one && all && !out.held.empty()) out.taken = out.held.front().second;
    return out;
}

bool QueueOwnershipAnalysisPass::checkDeclared(Operation *root, const RootInfo &info, Topology verdict,
                                               const std::string &label,
                                               llvm::ArrayRef<cir::CallOp> ctors, bool capExceeded,
                                               const char *summary, bool library, Type objTy) {
    std::string how, open;
    std::optional<int64_t> tag;
    // Where a library queue's diagnostics go: its constructor, or with none
    // seen, the queue itself.
    Operation *at = ctors.empty() ? root : cir::CallOp(ctors.front()).getOperation();
    if (!library) {
        tag = constructorTag(ctors);
    } else {
        LibraryDeclaration d = libraryDeclared(ctors, info);
        open = openWhy(objTy);
        how = d.how;
        const bool manyProducers = verdict == Topology::mpsc || verdict == Topology::mpmc ||
                                   verdict == Topology::unknown;
        const bool manyConsumers = verdict == Topology::spmc || verdict == Topology::mpmc ||
                                   verdict == Topology::unknown;
        // A type whose queues are all unknown is past checking whatever is
        // declared; say why, as for a shim queue below.
        auto poisoned = poisonWhy.find(objTy);
        // A side whose declaration is not known is checked only when this
        // translation unit has at most one thread on it.
        if (poisoned == poisonWhy.end() && ((d.producers == Declared::Unknown && manyProducers) ||
                                            (d.consumers == Declared::Unknown && manyConsumers))) {
            at->emitWarning() << "wtc: queue " << label << " cannot be checked: " << d.unknown;
            ++remarks;
            return true;
        }
        const bool oneProducer = d.producers == Declared::One, oneConsumer = d.consumers == Declared::One;
        tag = oneProducer && oneConsumer ? 1 : oneConsumer ? 3 : oneProducer ? 4 : 0;
        // A queue that declares nothing single has nothing to check: a
        // pool on the default ops, a ring created with no flags.
        // Unless the type has a single-thread form whose calls may be the
        // unknown ones: a ring created with no flags is single-producer
        // where rte_ring_sp_enqueue is called through its address.
        const bool declaresNothing =
            d.producers == Declared::Many && d.consumers == Declared::Many && !hasSingleForm(objTy);
        if (*tag == 0 && poisoned != poisonWhy.end() && !declaresNothing) {
            at->emitWarning() << "wtc: queue " << label << " cannot be checked: " << poisoned->second;
            ++remarks;
            return true;
        }
        // Declared for many on both sides: more cautious than needed when
        // the threads allow less, unless code out of sight may use it too.
        if (*tag == 0) {
            if (d.producers == Declared::Many && d.consumers == Declared::Many && open.empty() &&
                (verdict == Topology::spsc || verdict == Topology::mpsc || verdict == Topology::spmc)) {
                at->emitRemark() << "wtc: queue " << label
                                 << " is declared mpmc, but in this translation unit its threads allow "
                                 << stringifyTopology(verdict);
                ++remarks;
            }
            return true;
        }
    }
    if (!tag || *tag == 0) return true;  // nothing declared, or nothing readable
    // mpsc promises one consumer and any number of producers, spmc one
    // producer and any number of consumers; the others, one of each.
    const bool declaredMpsc = *tag == 3, declaredSpmc = *tag == 4;
    std::string declared = *tag == 2       ? "spsc_inline"
                           : declaredMpsc ? "mpsc"
                           : declaredSpmc ? "spmc"
                                          : "spsc";
    if (!how.empty()) declared += " (" + how + ")";
    if (verdict == Topology::spsc || (declaredMpsc && verdict == Topology::mpsc) ||
        (declaredSpmc && verdict == Topology::spmc)) {
        // A side declared single with no access at all holds vacuously:
        // in this translation unit nothing touches it, so nothing was
        // checked there. mpsc declares only its consumer single, spmc only
        // its producer.
        const bool producerSingle = *tag != 3, consumerSingle = *tag != 4;
        const bool noProducer = producerSingle && info.producers.accesses.empty();
        const bool noConsumer = consumerSingle && info.consumers.accesses.empty();
        InFlightDiagnostic r = at->emitRemark() << "wtc: queue " << label << ": declared " << declared << ", ";
        if (vacuousOutcome && (noProducer || noConsumer)) {
            const char *none = noProducer && noConsumer ? "producer or consumer" : noProducer ? "producer" : "consumer";
            // Both sides declared single and one of them seen: that one
            // is verified.
            if (producerSingle && consumerSingle && !(noProducer && noConsumer))
                r << "verified for its " << (noProducer ? "consumer" : "producer") << " and ";
            r << "vacuously satisfied: no " << none << " access in this translation unit";
            if (library && !open.empty()) r << "; " << open;
        } else {
            r << "verified";
            // A library queue may be shared with code the module does not
            // show: another file, another process, a library that takes it
            // whole or inside a structure. The verdict is about this one.
            if (library) r << " in this translation unit" << (open.empty() ? "" : "; " + open);
        }
        ++remarks;
        return true;
    }
    // Threads that take turns: every operation of a side with more than one
    // thread holds one mutex, which orders each after the one before. One
    // thread at a time is what the declaration asks.
    llvm::SmallVector<std::pair<const SideInfo *, SideLocks>, 2> locked;
    if (library && !capExceeded && !globalPoison && !poisonWhy.count(objTy)) {
        bool turns = true;
        std::string under;
        for (const SideInfo *side : {&info.producers, &info.consumers}) {
            const bool pushes = side == &info.producers;
            if ((pushes && declaredMpsc) || (!pushes && declaredSpmc) || countOf(*side) < 2) continue;
            locked.push_back({side, locksOf(*side)});
            const std::string &m = locked.back().second.taken;
            if (m.empty()) turns = false;
            else under += (under.empty() ? "" : ", and ") + std::string(pushes ? "its producers" : "its consumers") +
                          " take turns under the mutex " + m;
        }
        if (turns && !locked.empty()) {
            at->emitRemark() << "wtc: queue " << label << ": declared " << declared << ", verified in this translation unit"
                             << (open.empty() ? "" : "; " + open) << ": " << under;
            ++remarks;
            return true;
        }
    }
    auto noteLocks = [&](InFlightDiagnostic &d) {
        for (auto &[side, locks] : locked)
            for (auto &[op, mutex] : locks.held) {
                auto f = op->getParentOfType<cir::FuncOp>();
                d.attachNote(op->getLoc())
                    << (side == &info.producers ? "push" : "pop") << " in "
                    << (f ? llvm::demangle(f.getSymName().str()) : std::string("?"))
                    << (mutex.empty() ? ", no mutex held" : ", under the mutex " + mutex);
            }
    };
    // Certainly broken: on one side, two threads the module accounts for
    // that can both exist, or one that certainly stands for several.
    const char *exclusiveSide = nullptr, *conditionalSide = nullptr;
    for (const SideInfo *side : {&info.producers, &info.consumers}) {
        if (summary) break;
        const bool pushes = side == &info.producers;
        if ((pushes && declaredMpsc) || (!pushes && declaredSpmc)) continue;
        llvm::SmallVector<const Access *, 4> firstOfThread;
        llvm::SmallSet<unsigned, 4> seen;
        bool certainMany = false;
        for (const Access &a : side->accesses) {
            if (a.speculative || a.oneOf || (a.inst && a.inst->perhaps)) continue;
            if (a.many) certainMany = true;
            if (seen.insert(a.thread).second) firstOfThread.push_back(&a);
        }
        // Threads started on different arms of one branch cannot both
        // exist (ThreadInstanceWalk::exclusive), and two of those are no
        // proof of two producers.
        // Two threads each started under a condition of its own may be
        // exclusive too, by conditions the walk does not compare -- `if (!f)
        // spawn(a); ... if (f) spawn(b);` -- and are no proof either.
        bool coexist = false, conditional = false;
        for (size_t i = 0; i < firstOfThread.size() && !coexist; ++i)
            for (size_t j = i + 1; j < firstOfThread.size() && !coexist; ++j) {
                const unsigned ta = firstOfThread[i]->thread, tb = firstOfThread[j]->thread;
                if (walk->exclusive(ta, tb)) continue;
                if (walk->bothConditional(ta, tb)) { conditional = true; continue; }
                coexist = true;
            }
        if (!certainMany && !coexist) {
            if (firstOfThread.size() >= 2) {
                const char *what = pushes ? "push to it" : "pop from it";
                (conditional ? conditionalSide : exclusiveSide) = what;
            }
            continue;
        }
        InFlightDiagnostic d = at->emitError()
                               << "wtc: queue " << label << " is declared " << declared << " but ";
        if (certainMany) d << "many threads ";
        else d << firstOfThread.size() << " threads ";
        d << (pushes ? "push to it" : "pop from it");
        for (const Access *a : firstOfThread) {
            Diagnostic &n = d.attachNote(a->op->getLoc());
            n << (pushes ? "push" : "pop") << " on a thread that starts in " << a->entry;
            if (a->many) n << ", one of several started";
            if (a->spawned) {
                std::string w = whereOf(a->started);
                n << " at " << (w.empty() ? std::string("a spawn") : w);
            }
            else n << " (the program's own thread)";
        }
        // Where some hold a mutex, those that do not are the likely fault.
        if (llvm::any_of(locked, [](auto &l) {
                return llvm::any_of(l.second.held, [](auto &h) { return !h.second.empty(); });
            }))
            noteLocks(d);
        return false;
    }
    // Not as declared, but nothing certain: say why it could not be checked.
    InFlightDiagnostic w = at->emitWarning()
                           << "wtc: queue " << label << " is declared " << declared << "; cannot verify: ";
    if (!objTy) {
        cir::CallOp first = ctors.empty() ? cir::CallOp() : cir::CallOp(ctors.front());
        auto built = first ? dyn_cast<cir::PointerType>(first.getOperand(0).getType()) : cir::PointerType();
        objTy = built ? built.getPointee() : queueObjectType(root);
    }
    if (capExceeded) w << "the program has too many function instances";
    else if (globalPoison) w << "an access to some queue could not be attributed";
    else if (auto it = poisonWhy.find(objTy); it != poisonWhy.end()) w << it->second;
    else if (summary) w << summary;
    else if (const Access *u = unresolvedPutOf(info.producers); u && !declaredMpsc && countOf(info.producers) == 2)
        w << u->poolWhy;
    else if (llvm::any_of(info.producers.accesses, [](const Access &a) { return a.oneOf && a.poolWhy.empty(); }) ||
             llvm::any_of(info.consumers.accesses, [](const Access &a) { return a.oneOf; }))
        w << "an operation may act on it or on another queue";
    else if (conditionalSide)
        w << "the threads that " << conditionalSide << " are each started under a condition of its own, "
          << "and whether the conditions can hold together is not known";
    else if (exclusiveSide)
        w << "the threads that " << exclusiveSide << " are started on different arms of one branch, so "
          << "at most one of them exists, which the count does not tell";
    else if (auto through = [](const Access &a) { return a.inst && a.inst->perhaps && !a.speculative; };
             llvm::any_of(info.producers.accesses, through) || llvm::any_of(info.consumers.accesses, through))
        w << "a function that uses it is called through a pointer, by threads that may call another instead";
    else w << "a thread that uses it is one the module cannot account for (its caller is not visible)";
    noteLocks(w);
    return true;
}

// What a verdict rests on, for a person to hold against what they know of
// the program: the threads counted, which the analysis found, and what it
// took on trust (docs/audit.md, "One module is seen").
void QueueOwnershipAnalysisPass::reportFacts(const llvm::DenseMap<Key, Topology> &verdictOf) {
    // Uses of a queue in functions taken never to run, by the queue's type.
    llvm::MapVector<Type, llvm::SmallVector<std::pair<Operation *, std::string>, 2>> unrun;
    module.walk([&](cir::FuncOp f) {
        if (f.getBody().empty() || !walk->instancesOf(f).empty() || getSemanticKind(f) != SemanticOpKind::Unknown) return;
        bool told = false;
        f.walk([&](Operation *op) {
            if (told || !isQueueOp(op) || inLibraryBody(op)) return;
            told = true;
            unrun[queueObjectTypeOfOp(op)].push_back({op, shortName(f)});
        });
    });
    unsigned told = 0;
    for (auto &[key, info] : roots) {
        const Topology t = verdictOf.lookup(key);
        if (t == Topology::unknown) continue;
        ++told;
        const Type type = queueTypeOf(key);
        InFlightDiagnostic d = key.first->emitRemark() << "wtc: facts: queue " << labelOf(key, isWhole(key, type)) << ": "
                                                       << stringifyTopology(t) << " rests on these threads";
        for (auto [side, does, nobody] :
             {std::tuple{&info.producers, "pushes", "nothing pushes to it"}, std::tuple{&info.consumers, "pops", "nothing pops from it"}}) {
            if (side->accesses.empty()) d.attachNote(key.first->getLoc()) << "found: " << nobody;
            llvm::DenseSet<unsigned> seen;
            for (const Access &a : side->accesses) {
                if (!seen.insert(a.thread).second) continue;
                // By the program's own code: the first function of its own the
                // thread runs, and the line of its own that starts it.
                std::string first = a.entry;
                Location where = a.started;
                const Instance *root = a.inst;
                for (const Instance *i = a.inst; i; i = i->parent) {
                    if (!isSystemFunction(i->func)) first = shortName(i->func);
                    root = i;
                    if (!i->parent || i->parent->thread != i->thread) break;
                }
                for (const Instance *i = root; i && i->parent && i->site; i = i->parent) {
                    where = i->site->getLoc();
                    if (!isSystemFunction(i->parent->func)) break;
                }
                d.attachNote(where) << "found: " << does << " on "
                                    << (a.speculative ? "whatever thread calls " : a.many ? "several threads that run " : "one thread, that runs ")
                                    << first << (a.spawned && !a.speculative ? ", started here" : "");
            }
        }
        for (auto &[op, name] : unrun.lookup(type))
            d.attachNote(op->getLoc()) << "taken, not checked: " << name << ", which uses a queue of this type here, never runs: "
                                       << "nothing that runs names it";
    }
    if (!told) return;
    InFlightDiagnostic d = module.emitRemark() << "wtc: facts: taken for every queue above, not checked";
    const Location at = module.getLoc();
    if (namedElsewhereFile.empty())
        d.attachNote(at) << "this unit is the whole program but for libraries: no other file of the program names what is in it";
    else
        d.attachNote(at) << "the other files linked with it name only the " << namedElsewhere.size() << " symbols listed for them";
    d.attachNote(at) << "a library calls no function of the program but one it was handed the address of, and names none of "
                        "its queues";
    if (!otherLibraries.empty())
        d.attachNote(at) << "of " << otherLibraries.getValue()
                         << " too, which are not the language's: whether they load code of the program's was not looked at";
    d.attachNote(at) << "a queue is destroyed after its last use, also by a thread that is never joined";
}

// The calls --wtc-fuse rewrites get an attribute each. What it rests on
// (runtime/fuse.hpp) is asked here.
bool QueueOwnershipAnalysisPass::markFused(const FusionQueue &q, const FusionAnswer &answer, unsigned which) {
    std::string why;
    Operation *at = q.at;
    if (!q.known) why = "which threads push and pop is not known";
    else if (q.several) why = "several queues are made there, and counted as one";
    else if (answer.inTheWay) why = "the report above says what is in the way";
    else if (q.producers != 1 || q.consumers != 1)
        why = "it takes one thread that pushes and one that pops, and there may be others";
    else if (!q.spawn) why = "its consumer is not started by one std::thread at one place";
    for (auto *side : {&q.pushes, &q.pops})
        for (const FusionAccess &a : *side) {
            if (!why.empty()) break;
            auto pop = dyn_cast<QueuePopOp>(a.op);
            auto push = dyn_cast<QueuePushOp>(a.op);
            if (!isa<cir::CallOp>(a.op) &&
                (!ownQueue(a.op) || !(push || pop) || (push && (push.getBounded() || push.getBatch())) ||
                 (pop && (pop.getWait() || pop.getBounded() || pop.getBatch() || !pop.getTransfer() || !pop.getValue()))))
                why = "of the operations of a wtc::queue only push and try_pop(T&) can be", at = a.op;
            else if (libraryOp(a.op).viaMbuf != MbufFree::None) why = "it is a pool";
            else if (auto r = opRoots.find(a.op); r != opRoots.end() && (r->second.size() != 1 || poisonedOps.contains(a.op)))
                why = "an operation serves another queue too", at = a.op;
            // One that is perhaps not come to is this queue's where it is.
            else if (!a.certain && !a.perhaps) why = "an operation may be on another queue", at = a.op;
        }
    if (why.empty() && !answer.refused.empty()) why = answer.refused, at = answer.refusedAt;
    if (!why.empty()) {
        auto d = module.emitError() << "wtc: fuse: the consumer of queue " << q.label << " cannot be fused: " << why;
        d.attachNote(at->getLoc()) << "here";
        return false;
    }
    // What a consumer takes with goes before what it looks with: two may run
    // the same code.
    auto mark = [&](Operation *op, llvm::StringRef what) {
        auto was = op->getAttrOfType<StringAttr>(kFuseAttrName);
        if (!was || was.getValue() != "pop") op->setAttr(kFuseAttrName, StringAttr::get(&getContext(), what));
    };
    auto number = [&](Operation *op) {
        op->setAttr(kFuseWhichAttrName, IntegerAttr::get(IntegerType::get(&getContext(), 32), which));
    };
    for (const FusionAccess &a : q.pushes) number(a.op);
    const auto queue = TypeAttr::get(answer.queue ? answer.queue : cir::VoidType::get(&getContext()));
    for (const FusionAccess &a : q.pops) mark(a.op, "pop"), a.op->setAttr(kFuseQueueAttrName, queue);
    for (Operation *op : answer.looks) mark(op, "look"), op->setAttr(kFuseQueueAttrName, queue);
    for (Operation *op : answer.rounds) mark(op, "round");
    for (Operation *op : answer.guards) mark(op, "guard");
    number(q.spawn);
    mark(q.spawn, answer.stays ? "spawn-stays" : "spawn");
    return true;
}

bool QueueOwnershipAnalysisPass::reportFusions(const llvm::DenseMap<Key, Topology> &verdictOf) {
    std::vector<FusionQueue> queues;
    for (auto &[key, info] : roots) {
        FusionQueue q;
        q.label = labelOf(key, isWhole(key, queueTypeOf(key)));
        q.at = key.first;
        q.producers = countOf(info.producers);
        q.consumers = countOf(info.consumers);
        q.known = verdictOf.lookup(key) != Topology::unknown;
        q.several = key.second == kElementsOffset || key.second == kAbstractOffset ||
                    (isa<cir::CallOp>(key.first) && !walk->siteRunsOnce(key.first));
        for (auto [side, to] : {std::pair{&info.producers, &q.pushes}, std::pair{&info.consumers, &q.pops}})
            for (const Access &a : side->accesses) {
                if (!a.inst) continue;
                FusionAccess f{a.op, a.thread, {a.op}, {}};
                const Instance *i = a.inst;
                for (; i->parent && i->parent->thread == i->thread && i->site; i = i->parent)
                    f.chain.push_back(i->site);
                // The std::thread made in the program's own code: the
                // library's constructor may serve several.
                if (side == &info.consumers && i->parent && i->site) {
                    cir::FuncOp starts = lookupCallee(i->site);
                    if (starts && starts.getSymName().contains("6thread15_M_start_thread")) {
                        cir::CallOp at = i->site;
                        const Instance *in = i->parent;
                        while (in && isSystemFunction(in->func) && in->site) at = in->site, in = in->parent;
                        if (in && !isSystemFunction(in->func) && walk->siteRunsOnce(at)) q.spawn = at;
                    }
                }
                f.entry = i->func;
                f.certain = !a.speculative && !a.oneOf && !a.inst->perhaps;
                f.perhaps = !a.speculative && !a.oneOf && a.inst->perhaps;
                to->push_back(std::move(f));
            }
        queues.push_back(std::move(q));
    }
    PathFields fields(module);
    llvm::SmallVector<llvm::StringRef> names;
    llvm::StringRef(fuseQueue).split(names, ',', -1, /*KeepEmpty=*/false);
    llvm::SmallVector<size_t> fused;
    for (llvm::StringRef name : names) {
        llvm::SmallVector<size_t> its;
        for (size_t i = 0; i < queues.size(); ++i) {
            const llvm::StringRef label(queues[i].label);
            if (label.contains(name) || (label.starts_with("@") && llvm::StringRef("@" + llvm::demangle(label.drop_front().str())).contains(name)))
                its.push_back(i);
        }
        if (its.size() != 1 || llvm::is_contained(fused, its[0])) {
            auto d = module.emitError() << "wtc: fuse: "
                                        << (its.empty()       ? "no queue's name has "
                                            : its.size() == 1 ? "a queue is named twice, by "
                                                              : "several queues' names have ")
                                        << name << (its.size() == 1 ? "" : " in it");
            for (const FusionQueue &q : queues) d.attachNote(q.at->getLoc()) << "queue " << q.label;
            return false;
        }
        fused.push_back(its[0]);
        queues[its[0]].fused = true;
    }
    if (fused.size() > 8) return module.emitError() << "wtc: fuse: more than eight queues", false;
    for (size_t i = 0; i < queues.size(); ++i) {
        const auto *at = llvm::find(fused, i);
        const bool it = at != fused.end();
        if (!fusionReport && !it) continue;
        const FusionAnswer a = reportFusion(module, queues, i, fields, it, fuseLinked);
        if (it && !markFused(queues[i], a, static_cast<unsigned>(at - fused.begin()))) return false;
    }
    return true;
}

void QueueOwnershipAnalysisPass::writeVerdicts(bool capExceeded) {
    MLIRContext *ctx = &getContext();
    llvm::DenseMap<Key, Topology> verdictOf;
    auto ctorsOf = collectQueueConstructors(module);
    bool contractsHold = true;

    for (auto &[key, info] : roots) {
        Topology t;
        const unsigned p = countOf(info.producers), c = countOf(info.consumers);
        const Type objTy = queueTypeOf(key);
        // An array whose constructors build queues of different types has
        // no type to check the poisoned ones against.
        if (globalPoison || capExceeded || (objTy && poisonedTypes.count(objTy)) ||
            (key.second == kElementsOffset && !objTy))
            t = Topology::unknown;
        else if (p <= 1 && c <= 1)
            t = Topology::spsc;   // one side empty is still safe for an SPSC ring
        else if (p >= 2 && c <= 1)
            t = Topology::mpsc;
        else if (p <= 1 && c >= 2)
            t = Topology::spmc;
        else
            t = Topology::mpmc;
        verdictOf[key] = t;

        Operation *root = key.first;
        const bool whole = isWhole(key, objTy);
        const bool library = libraryKeys.contains(key);
        const std::string label = labelOf(key, whole);
        const char *noCarrier = nullptr;
        Operation *carrier = library ? nullptr : whole ? root : carrierOf(key, noCarrier);
        if (carrier) {
            carrier->setAttr(kTopologyAttrName, TopologyAttr::get(ctx, t));
            // The counts, for the progress check: one side's threads as a
            // number where the program fixes it. A side counted as one
            // although several of its threads are seen (started on the arms
            // of one branch) is one; a queue whose topology is unknown has
            // no counts.
            if (t != Topology::unknown)
                for (auto [n, side, attr] : {std::tuple{p, &info.producers, kProducersCountAttrName},
                                             std::tuple{c, &info.consumers, kConsumersCountAttrName}}) {
                    const Count k = n == 0 ? Count::zero() : n == 1 ? Count::one() : side->total();
                    carrier->setAttr(attr, StringAttr::get(ctx, k.str()));
                }
            carrier->setAttr(kQueueIdAttrName, IntegerAttr::get(IntegerType::get(ctx, 64), idOf(key)));
            if (!whole) carrier->setAttr(kQueueNameAttrName, StringAttr::get(ctx, label));
        }
        root->emitRemark() << "wtc: queue " << label << ": " << stringifyTopology(t)
                           << " (producers: " << (p == 2 ? "many" : std::to_string(p))
                           << ", consumers: " << (c == 2 ? "many" : std::to_string(c)) << ")";
        ++remarks;
        // A side counted as one although several threads touch it.
        for (auto [n, side, what] : {std::tuple{p, &info.producers, "producers"},
                                     std::tuple{c, &info.consumers, "consumers"}})
            if (n == 1 && side->count() == 2) {
                root->emitRemark() << "wtc: queue " << label << ": " << what << ": "
                                   << side->threads.size()
                                   << " threads, started on different arms of one branch, so at most one exists";
                ++remarks;
            }
        // What a programmer would change to get a smaller count.
        for (auto [n, side, what] : {std::tuple{p, &info.producers, "producers"},
                                     std::tuple{c, &info.consumers, "consumers"}})
            if (n == 2)
                if (std::string w = whyMany(*side); !w.empty()) {
                    root->emitRemark() << "wtc: queue " << label << ": many " << what << ": " << w;
                    ++remarks;
                }
        // A side that is many only because one counted loop starts its
        // threads has one thread when the loop runs at most once, which the
        // program knows before the loop runs: the loop is recorded for the
        // specialisation pass, which can choose the implementation then.
        if (carrier && t != Topology::unknown)
            for (auto [n, side, what, attr, viaAttr] :
                 {std::tuple{p, &info.producers, "producers", kProducersLoopAttrName, kProducersViaAttrName},
                  std::tuple{c, &info.consumers, "consumers", kConsumersLoopAttrName, kConsumersViaAttrName}}) {
                Operation *loop = n == 2 ? side->countLoop() : nullptr;
                if (!loop) continue;
                if (cir::GlobalOp g = boundElsewhere(loop, side->countVia())) {
                    root->emitRemark() << "wtc: queue " << label << ": " << what << ": the loop at "
                                       << whereOf(loop->getLoc(), /*fileOnly=*/true) << " runs as many times as "
                                       << llvm::demangle(g.getSymName().str())
                                       << " says, which another translation unit may write";
                    ++remarks;
                    continue;
                }
                auto [it, fresh] = loopIds.try_emplace(loop, static_cast<int64_t>(loopIds.size()));
                if (fresh)
                    loop->setAttr(kSpawnLoopAttrName, IntegerAttr::get(IntegerType::get(ctx, 64), it->second));
                carrier->setAttr(attr, IntegerAttr::get(IntegerType::get(ctx, 64), it->second));
                InFlightDiagnostic d = root->emitRemark()
                                       << "wtc: queue " << label << ": " << what
                                       << ": one thread per iteration of the loop at "
                                       << whereOf(loop->getLoc(), /*fileOnly=*/true);
                if (Operation *via = side->countVia()) {
                    auto [vt, vfresh] = viaIds.try_emplace(via, static_cast<int64_t>(viaIds.size()));
                    if (vfresh)
                        via->setAttr(kSpawnViaAttrName, IntegerAttr::get(IntegerType::get(ctx, 64), vt->second));
                    carrier->setAttr(viaAttr, IntegerAttr::get(IntegerType::get(ctx, 64), vt->second));
                    d << ", run by the call at " << whereOf(via->getLoc(), /*fileOnly=*/true);
                }
                d << ", so one when it runs at most once";
                ++remarks;
            }
        if (!carrier && !library && t == Topology::spsc) {
            root->emitRemark() << "wtc: queue " << label << " keeps the general-purpose implementation: "
                               << noCarrier;
            ++remarks;
        }
        llvm::SmallVector<cir::CallOp, 2> ctors;
        if (whole && !library) {
            if (auto it = ctorsOf.find(root); it != ctorsOf.end()) ctors.assign(it->second.begin(), it->second.end());
        } else if (auto it = keyCtors.find(key); it != keyCtors.end()) {
            for (Operation *c : it->second) ctors.push_back(cast<cir::CallOp>(c));
        }
        // A library queue declares through its calls too, so it is checked
        // even when its constructor is out of sight.
        if (!ctors.empty() || library) {
            const char *summary =
                key.second == kElementsOffset
                    ? "it stands for every element of an array, counted together, and each element may have "
                      "threads of its own"
                : isa<cir::CallOp>(root) && !walk->siteRunsOnce(root)
                    ? "it is one of the objects one allocation site makes, and the threads may each have their own"
                    : nullptr;
            contractsHold &= checkDeclared(root, info, t, label, ctors, capExceeded, summary, library,
                                           library ? objTy : Type());
        }
    }
    if (!contractsHold) signalPassFailure();
    if (factsReport) reportFacts(verdictOf);
    if ((fusionReport || !fuseQueue.empty()) && !reportFusions(verdictOf)) signalPassFailure();

    // Each operation gets the meet over every queue it may act on; a
    // library's calls stay as the program wrote them.
    for (auto &[op, ks] : opRoots) {
        if (libraryOp(op)) continue;
        Topology t = Topology::unknown;
        bool first = true;
        for (const Key &k : ks) {
            Topology kt = verdictOf.lookup(k);
            if (first) { t = kt; first = false; }
            else if (kt != t) { t = Topology::unknown; }
        }
        op->setAttr("topology", TopologyAttr::get(ctx, t));
        // An operation that was also reached with a handle the analysis
        // could not place may act on any queue of its type. It has neither
        // number: the queues that were placed are not all there are. Nor
        // has one of a walk that gave up, which may have met more.
        if (poisonedOps.contains(op) || capExceeded) continue;
        // An operation that may act on several queues has no queue_id: a
        // later pass reading it would treat the others' operations as
        // unrelated to this one. It lists them all instead.
        if (ks.size() != 1) {
            llvm::SmallVector<int64_t, 4> ids;
            for (const Key &k : ks) ids.push_back(idOf(k));
            llvm::sort(ids);
            op->setAttr(kQueueIdsAttrName, DenseI64ArrayAttr::get(ctx, ids));
            continue;
        }
        op->setAttr("queue_id", IntegerAttr::get(IntegerType::get(ctx, 64), idOf(ks.front())));
    }
    // Poisoned operations that resolved to nothing: unknown, explicitly.
    module.walk([&](Operation *op) {
        if (isQueueOp(op) && !libraryOp(op) && !op->getAttr("topology"))
            op->setAttr("topology", TopologyAttr::get(ctx, Topology::unknown));
    });
}

// Whether a function allocates an object of one of these types, or one that
// holds one: what its allocation is taken for says.
static bool makesOneOf(cir::FuncOp f, const llvm::DenseSet<Type> &types) {
    return f.walk([&](cir::CastOp c) {
                auto from = c.getSrc().getDefiningOp<cir::CallOp>();
                auto to = dyn_cast<cir::PointerType>(c.getResult().getType());
                if (!from || !to || !isAllocator(lookupCallee(from))) return WalkResult::advance();
                return llvm::any_of(types, [&](Type q) { return holdsByValue(to.getPointee(), q); })
                           ? WalkResult::interrupt()
                           : WalkResult::advance();
            }).wasInterrupted();
}

// std::make_unique<T> is one function whichever call of it runs, with one
// allocation and one constructor call in it: two queues it makes were one
// object to the analysis, and had one tag. Where it makes a queue, or what
// holds one, each call beyond the first gets a copy of its own, so that the
// two are told apart, and named by where they are made.
void QueueOwnershipAnalysisPass::giveEachMakerItsOwn() {
    llvm::DenseSet<Type> queues;
    llvm::MapVector<Operation *, llvm::SmallVector<cir::CallOp, 2>> calls;
    llvm::SmallVector<cir::FuncOp, 4> making;
    {
        const SymbolNames symbols(module);   // until a copy is added
        module.walk([&](Operation *op) {
            if (isQueueOp(op))
                if (Type t = queueObjectTypeOfOp(op)) queues.insert(t);
            auto call = dyn_cast<cir::CallOp>(op);
            if (!call || !call.getCallee() || !call.getCallee()->starts_with("_ZSt11make_uniqueI")) return;
            if (cir::FuncOp f = lookupCallee(call); f && !f.getBody().empty()) calls[f].push_back(call);
        });
        if (queues.empty()) return;
        for (auto &[op, sites] : calls)
            // Past this many, a program makes them in bulk, and a copy each
            // buys nothing.
            if (sites.size() <= 16 && makesOneOf(cast<cir::FuncOp>(op), queues)) making.push_back(cast<cir::FuncOp>(op));
    }
    for (cir::FuncOp f : making) {
        for (auto [i, call] : llvm::enumerate(calls[f])) {
            cir::FuncOp mine = f;
            if (i) {
                mine = cast<cir::FuncOp>(f->clone());
                mine.setSymName((f.getSymName() + ".wtc_made" + std::to_string(i)).str());
                mine.setLinkage(cir::GlobalLinkageKind::InternalLinkage);
                mine.setComdat(false);
                mine->removeAttr("sym_visibility");
                f->getBlock()->getOperations().insertAfter(Block::iterator(f.getOperation()), mine);
                call.setCalleeAttr(FlatSymbolRefAttr::get(mine.getSymNameAttr()));
            }
            mine.walk([&](cir::CallOp inner) { inner->setLoc(call.getLoc()); });
        }
    }
}

// The signature in "std::function<SIG>::..." or "std::_Function_handler<SIG,
// F>::...", as the demangler writes it.
static llvm::StringRef signatureIn(llvm::StringRef name, llvm::StringRef head) {
    if (!name.consume_front(head)) return {};
    int depth = 0;
    for (size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        if (depth == 0 && (c == ',' || c == '>')) return name.take_front(i);
        if (c == '<' || c == '(') ++depth;
        if ((c == '>' && (i == 0 || name[i - 1] != '-')) || c == ')') --depth;
    }
    return {};
}

// Where the points-to sets do not say what calls a function the program
// keeps in a std::function, its type does: the handler of a callable for
// one signature has its address taken by std::function's constructor and
// assignment alone, and is called by the call operator of a std::function
// of that signature and nothing else. So it runs on the threads that call
// one, and not on any. A library with no body here that takes a
// std::function of the signature may call it itself.
static void addStdFunctionCalls(ModuleOp module, PointsTo::CallTargets &calls) {
    llvm::DenseSet<Operation *> known;
    for (auto &[call, fns] : calls)
        for (Operation *f : fns) known.insert(f);
    std::map<std::string, llvm::SmallVector<cir::CallOp, 2>> callers;
    std::map<std::string, llvm::SmallVector<cir::FuncOp, 4>> handlers;
    for (cir::FuncOp f : module.getOps<cir::FuncOp>()) {
        if (f.getBody().empty()) continue;
        const llvm::StringRef n = f.getSymName();
        if (n.starts_with("_ZNKSt8functionI") && n.contains("EEclE")) {
            const std::string sig = signatureIn(llvm::demangle(n.str()), "std::function<").str();
            if (!sig.empty())
                f.walk([&](cir::CallOp c) {
                    if (c.isIndirect()) callers[sig].push_back(c);
                });
        } else if (n.starts_with("_ZNSt17_Function_handlerI") && n.contains("E9_M_invokeE") && !known.contains(f)) {
            std::string d = llvm::demangle(n.str());
            const std::string head = "std::_Function_handler<";
            const size_t at = d.find(head);   // after what it returns, for one written so
            const std::string sig =
                at == std::string::npos ? "" : signatureIn(llvm::StringRef(d).substr(at), head).str();
            if (!sig.empty()) handlers[sig].push_back(f);
        }
    }
    if (handlers.empty()) return;
    // A handler named anywhere but in std::function's own functions, and
    // the signatures a function with no body here takes one of.
    llvm::DenseSet<Operation *> elsewhere;
    if (auto uses = SymbolTable::getSymbolUses(&module.getBodyRegion()))
        for (const SymbolTable::SymbolUse &use : *uses) {
            const llvm::StringRef to = use.getSymbolRef().getRootReference().getValue();
            if (!to.starts_with("_ZNSt17_Function_handlerI")) continue;
            auto in = use.getUser()->getParentOfType<cir::FuncOp>();
            if (!in || !in.getSymName().starts_with("_ZNSt8functionI"))
                if (auto f = symbolIn<cir::FuncOp>(module, to)) elsewhere.insert(f);
        }
    llvm::StringSet<> handedOut;
    llvm::DenseSet<Type> looked;
    std::function<void(Type)> look = [&](Type t) {
        while (true) {
            if (auto p = dyn_cast<cir::PointerType>(t)) t = p.getPointee();
            else if (auto a = dyn_cast<cir::ArrayType>(t)) t = a.getElementType();
            else break;
        }
        auto r = dyn_cast<cir::RecordType>(t);
        if (!r || !looked.insert(r).second || r.isIncomplete()) return;
        if (r.getName()) {
            const std::string name = r.getName().getValue().str();
            if (llvm::StringRef sig = signatureIn(name, "std::function<"); !sig.empty()) handedOut.insert(sig);
        }
        for (Type m : r.getMembers()) look(m);
    };
    module.walk([&](cir::CallOp c) {
        cir::FuncOp f = lookupCallee(c);
        if (!f || !f.getBody().empty() || touchesOnlyItsArguments(f)) return;
        // What is deleted is not called.
        if (f.getSymName().starts_with("_ZdlPv") || f.getSymName().starts_with("_ZdaPv")) return;
        for (Type t : f.getFunctionType().getInputs()) look(t);
    });
    for (auto &[sig, fns] : handlers) {
        auto by = callers.find(sig);
        if (by == callers.end() || handedOut.contains(sig)) continue;
        for (cir::FuncOp f : fns) {
            if (elsewhere.contains(f)) continue;
            for (cir::CallOp c : by->second)
                if (auto pt = dyn_cast<cir::PointerType>(c->getOperand(0).getType());
                    pt && pt.getPointee() == f.getFunctionType())
                    calls[c].push_back(f);
        }
    }
}

// A class or an operation the user named that no function here bears leaves
// nothing to check, and a check that has looked at nothing must not pass for
// one that found nothing wrong. Where this is all of the program, that is an
// error. Where other files of it are not seen (one compiled with -c, or
// linked with files compiled apart), the class may be used in those alone,
// and one command line may serve them all: a warning.
bool QueueOwnershipAnalysisPass::namedQueuesAreHere() {
    const bool all = !openWorld && namedElsewhereFile.empty();
    bool good = true;
    for (const NamedQueueGap &g : namedQueueGaps(module, namedQueues)) {
        const bool fatal = g.nothing && all;
        InFlightDiagnostic d = fatal ? module.emitError() : module.emitWarning();
        d << "wtc: named-queues: " << g.what
          << (!g.nothing ? "; those named beside it are checked without it"
              : all      ? ", so nothing was checked for it"
                         : ", so nothing was checked for it in this file; other files of the program are not seen");
        for (const std::string &n : g.notes) d.attachNote() << n;
        good &= !fatal;
    }
    return good;
}

void QueueOwnershipAnalysisPass::runOnOperation() {
    module = getOperation();
    namedQueues.clear();
    if (auto wrong = parseNamedQueues(namedQueueList, namedQueues)) {
        module.emitError() << "wtc: named-queues: " << *wrong;
        return signalPassFailure();
    }
    libraryFunctions.clear();
    giveEachMakerItsOwn();
    const SymbolNames symbols(module);
    roots.clear(); poisonedTypes.clear(); poisonWhy.clear(); opRoots.clear();
    ctorKeys.clear(); keyCtors.clear(); ctorUnplaced.clear(); keyType.clear();
    memberCtors.clear(); abstractKeys.clear(); elementKeys.clear(); layout.reset();
    keyCtorInst.clear(); ctorOpInst.clear(); captureStores.clear(); libraryKeys.clear(); openWhyCache.clear();
    loopIds.clear(); viaIds.clear();
    libraryFunctions.clear(); unresolvedPuts.clear(); mbufPoolKeys.clear(); mbufLink.reset();
    defaultOpsSet.reset(); objectPools.clear(); singleForm.clear();
    globalPoison = false; remarks = 0; sets.reset(); sections.reset();
    namedElsewhere.clear();
    otherNamesRead = false;
    namedByOtherName.clear();
    namedStructors.clear();
    openWorld = openWorldOption;
    openWorldWhy = "the unit is built to be linked with other files of the program";
    // Without main the rest of the program is elsewhere, and may name
    // anything, unless the files that make it up are listed: then they
    // name what the list says.
    if (!openWorld && namedElsewhereFile.empty()) {
        auto mainFn = symbolIn<cir::FuncOp>(module, "main");
        if (!mainFn || mainFn.getBody().empty()) {
            openWorld = true;
            openWorldWhy = "this unit has no main, so the rest of the program is elsewhere";
        }
    }
    if (!namedElsewhereFile.empty()) {
        auto buf = llvm::MemoryBuffer::getFile(namedElsewhereFile.getValue());
        if (!buf) {
            module.emitError() << "wtc: cannot read the symbols named elsewhere from " << namedElsewhereFile.getValue();
            return signalPassFailure();
        }
        llvm::SmallVector<llvm::StringRef, 64> lines;
        (*buf)->getBuffer().split(lines, '\n', -1, false);
        for (llvm::StringRef l : lines)
            if (!(l = l.trim()).empty()) namedElsewhere.insert(l);
    }
    if (!namedQueuesAreHere()) return signalPassFailure();
    if (failed(world.init(module, ClosedWorldOptions{openWorld, namedElsewhereFile, definedElsewhereFile, workBudget,
                                                     explain})))
        return signalPassFailure();
    poisonedOps.clear();

    // A function that can reach neither a queue operation nor a queue's
    // constructor cannot affect a verdict, nor which call builds a queue.
    // The predicate needs the walk that owns the memo table, and the walk
    // needs the predicate, so the lambda is named: a temporary would die at
    // the end of the constructor call and leave function_ref dangling.
    ThreadInstanceWalk *self = nullptr;
    // A modelled library's bodies are walked like any other when they reach
    // the program's code (a functor handed to consume_one, an element's
    // constructor inside emplace), which may use queues of its own. The
    // modelled operations inside them are not counted (inLibraryBody), nor
    // do they make a body worth entering: DPDK's chains of inline ring
    // functions reach nothing of the program's.
    auto relevant = [&](cir::FuncOp f) {
        return self->reachesOp(f, [this](Operation *op) {
            return isQueueOpOrConstructor(op) && !inLibraryBody(op);
        });
    };
    ThreadInstanceWalk walk(module, relevant);
    // A function another unit may call runs on threads this one cannot
    // count; main is the program's own, run once. An inline function or a
    // template instance (linkonce) is each unit's own copy: what another
    // unit's copy touches is its own, or a queue that unit could name,
    // which escapes (poisonEscapes).
    // So may a library call one that takes the place of its own, operator new
    // say, whoever else the program is made of.
    auto callableElsewhere = [this](cir::FuncOp f) {
        const auto l = f.getLinkage();
        return f.getSymName() != "main" &&
               (l == cir::GlobalLinkageKind::ExternalLinkage || l == cir::GlobalLinkageKind::WeakAnyLinkage ||
                l == cir::GlobalLinkageKind::WeakODRLinkage) &&
               (visibleElsewhere(f) || replacesLibrarys(f));
    };
    walk.setCallableElsewhere(callableElsewhere);
    // Where all the code that may call a function by its name is known, one
    // that nothing live refers to never runs.
    const bool callersKnown = !otherCode(/*callsOnly=*/true);
    auto mayBeCalled = [this](cir::FuncOp f) { return visibleElsewhere(f) || replacesLibrarys(f); };
    if (callersKnown) walk.setUncalledDead(mayBeCalled);
    // A pointer read from memory is one of those the walk saw stored there
    // only if the points-to sets know of no other.
    const std::optional<std::string> other = otherCode();
    wholeProgram = !other;
    otherCodeWhy = other && !openWorld && namedElsewhereFile.empty() ? *other : "";
    auto checkLoads = [&](bool on) {
        if (!on) return walk.setLoadCheck(nullptr);
        walk.setLoadCheck([this](Value at, llvm::ArrayRef<Value> stored, llvm::ArrayRef<Attribute> constants) {
            return pointsTo().holdsOnly(at, stored, constants);
        });
    };
    checkLoads(true);
    self = &walk;
    this->walk = &walk;

    // A function whose address is taken runs on any thread, unless the sets
    // know every call of it (a std::function a class keeps and calls). They
    // are asked only where one reaches a queue. A trial walk finds the calls
    // the walk does not enter; what they reach stays callable from anywhere.
    // The sets are asked of a whole program. What a std::function's type says
    // holds beside a library too, which knows none of the program's; not
    // beside another file of the program, which may call one it is handed.
    bool callbacks = false;
    if (wholeProgram || callersKnown)
        module.walk([&](cir::FuncOp f) {
            callbacks |= !f.getBody().empty() && getSemanticKind(f) == SemanticOpKind::Unknown &&
                         walk.isAddressTaken(f) && relevant(f);
        });
    if (callbacks) {
        PointsTo::CallTargets calls;
        if (wholeProgram) calls = pointsTo().calledOnlyHere();
        addStdFunctionCalls(module, calls);
        while (!calls.empty()) {
            ThreadInstanceWalk trial(module, relevant);
            self = &trial;
            trial.setCallableElsewhere(callableElsewhere);
            if (callersKnown) trial.setUncalledDead(mayBeCalled);
            trial.setIndirectCalls(calls);
            trial.run([](Instance &) {}, [](cir::FuncOp) {});
            const llvm::DenseSet<Operation *> lost = trial.calledOutOfSight();
            if (trial.capExceeded()) calls.clear();
            if (lost.empty() || calls.empty()) break;
            PointsTo::CallTargets kept;
            for (auto &[call, fns] : calls)
                for (Operation *f : fns)
                    if (!lost.contains(f)) kept[call].push_back(f);
            calls = std::move(kept);
        }
        self = &walk;
        walk.setIndirectCalls(std::move(calls));
    }

    // Every queue operation under every instance, resolved once the walk
    // is over: a pointer loaded from a field is placed under each instance
    // of every function that stores it, and in the middle of the walk some
    // of those instances do not exist yet.
    llvm::SmallVector<std::pair<Operation *, Instance *>, 32> visits, ctorVisits;
    walk.run(
        [&](Instance &inst) {
            inst.func.walk([&](Operation *op) {
                if (inLibraryBody(op)) return;
                if (isQueueOp(op)) visits.push_back({op, &inst});
                else if (isQueueConstructor(op)) ctorVisits.push_back({op, &inst});
            });
        },
        [&](cir::FuncOp f) { poisonReachable(f); });

    // What each constructor call builds. A queue inside a struct is built
    // by the struct's constructor, under the instance that constructs that
    // object; a heap queue by the call after its allocation.
    for (auto [op, inst] : ctorVisits) {
        auto call = cast<cir::CallOp>(op);
        if (auto [ci, first] = ctorOpInst.try_emplace(op, inst); !first && ci->second != inst)
            ci->second = kAmbiguous;
        // rte_ring_create is the allocation and the constructor in one: the
        // ring is the object the call hands back, which the walk places at
        // the call itself.
        if (isLibraryCreate(op)) {
            auto made = call.getNumResults() ? dyn_cast<cir::PointerType>(call.getResult().getType())
                                             : cir::PointerType();
            if (!made) { ctorUnplaced.insert(op); continue; }
            const Key k{op, 0};
            ctorKeys[op].insert(k);
            keyCtors[k].insert(op);
            keyType.try_emplace(k, made.getPointee());
            auto [ci, first] = keyCtorInst.try_emplace(k, inst);
            if (!first && ci->second != inst) ci->second = kAmbiguous;
            if (libraryCall(call).kind == LibraryQueueKind::Mempool) {
                if (mayHoldMbufs(call)) mbufPoolKeys.insert(k);
                else objectPools.insert(k);
            }
            continue;
        }
        auto built = dyn_cast<cir::PointerType>(call.getOperand(0).getType());
        // A library queue built where the walk cannot name the object --
        // rte_ring_init on an element of an array, say -- leaves its
        // declaration unread wherever its pushes and pops land: every
        // queue of its type is unknown, rather than undeclared.
        const bool library = static_cast<bool>(libraryCall(call));
        // An array of queues the front end builds element by element.
        if (built) {
            llvm::SmallVector<Operation *, 2> arrays = arrayCtorRoots(call.getOperand(0), inst);
            for (Operation *root : arrays) {
                const Key k{root, kElementsOffset};
                elementKeys.insert(k);
                ctorKeys[op].insert(k);
                keyCtors[k].insert(op);
                auto [it, fresh] = keyType.try_emplace(k, built.getPointee());
                if (!fresh && it->second != built.getPointee()) it->second = Type();
                auto [ci, first] = keyCtorInst.try_emplace(k, inst);
                if (!first && ci->second != inst) ci->second = kAmbiguous;
            }
            if (!arrays.empty()) continue;
        }
        for (const Place &pl : walk.resolvePlaces(call.getOperand(0), inst)) {
            // An element of an array, built with an index the walk cannot
            // read -- `new (&qs[i]) queue` in a loop: every element.
            if (built && pl.root && (pl.unknownIndex || pl.loop)) {
                const Key k{pl.root, kElementsOffset};
                elementKeys.insert(k);
                ctorKeys[op].insert(k);
                keyCtors[k].insert(op);
                auto [it, fresh] = keyType.try_emplace(k, built.getPointee());
                if (!fresh && it->second != built.getPointee()) it->second = Type();
                auto [ci, first] = keyCtorInst.try_emplace(k, inst);
                if (!first && ci->second != inst) ci->second = kAmbiguous;
                continue;
            }
            if (!built || !pl.root || pl.unknownIndex || pl.loop) {
                ctorUnplaced.insert(op);
                if (library && built && poisonedTypes.insert(built.getPointee()).second) {
                    poisonWhy[built.getPointee()] =
                        "a queue of its type is built where the analysis cannot name the object";
                    call.emitRemark() << "wtc: this queue is built where the analysis cannot name the "
                                         "object; every queue of its type is now unknown";
                    ++remarks;
                }
                continue;
            }
            const Key k{pl.root, pl.offset};
            ctorKeys[op].insert(k);
            keyCtors[k].insert(op);
            // A pool made out of sight, set up here: it may hold mbufs.
            if (library && libraryCall(call).kind == LibraryQueueKind::Mempool && !isLibraryCreate(pl.root))
                mbufPoolKeys.insert(k);
            auto [it, fresh] = keyType.try_emplace(k, built.getPointee());
            if (!fresh && it->second != built.getPointee()) it->second = Type();   // two types: neither
            auto [ci, first] = keyCtorInst.try_emplace(k, inst);
            if (!first && ci->second != inst) ci->second = kAmbiguous;
        }
        // The member of a record this call builds, whatever object; the
        // call is visited once per instance of its function.
        if (std::optional<AbstractQueue> m = memberOf(call.getOperand(0), inst)) {
            auto &calls = memberCtors[{m->record, m->offset}];
            if (!llvm::is_contained(calls, op)) calls.push_back(op);
        }
    }

    struct Resolved {
        Operation *op;
        Instance *inst;
        llvm::SmallVector<Key, 4> rs;
    };
    llvm::SmallVector<Resolved, 32> resolved;
    llvm::SmallSetVector<Operation *, 4> abstractUsed;   // constructor calls some access fell back to
    // The places each access may name, once: an array is counted as one
    // queue only when some access or constructor reaches it with an index
    // the walk cannot read, or one constructor call builds every element;
    // read only with constant indices, and built element by element, each
    // element stays a queue of its own.
    // A free whose pool the analysis cannot name puts into some pool that
    // may hold mbufs; it is counted on each of them once all are known.
    llvm::erase_if(visits, [&](const std::pair<Operation *, Instance *> &v) {
        if (libraryOp(v.first).viaMbuf == MbufFree::None) return false;
        std::string why;
        if (mbufPool(v.first, &why)) return false;
        unresolvedPuts.push_back({v.first, v.second, why});
        return true;
    });
    //
    // Where the program builds one queue of a type, a handle that reads as
    // that queue can be no other, and the points-to sets, which cost more
    // than all the rest, are not asked about what it is loaded from.
    llvm::DenseMap<Type, unsigned> built;
    if (wholeProgram) {
        for (auto &[k, t] : keyType)
            if (t) ++built[t];
        module.walk([&](cir::CallOp call) {
            if (!isQueueConstructor(call) || isLibraryCreate(call) || inLibraryBody(call)) return;
            auto keys = ctorKeys.find(call);
            if (keys != ctorKeys.end() && !keys->second.empty() && !ctorUnplaced.contains(call)) return;
            if (auto p = dyn_cast<cir::PointerType>(call.getOperand(0).getType())) built[p.getPointee()] += 2;
        });
    }
    auto onlyOne = [&](Operation *op) { return built.lookup(queueObjectTypeOfOp(op)) == 1; };
    llvm::SmallVector<llvm::SmallVector<Place, 4>, 32> placesOf(visits.size());
    for (bool checked : {true, false}) {
        if (!checked) checkLoads(false);
        for (auto [vi, visit] : llvm::enumerate(visits))
            if (onlyOne(visit.first) != checked) placesOf[vi] = walk.resolvePlaces(queueOf(visit.first), visit.second);
    }
    checkLoads(true);
    for (auto [vi, visit] : llvm::enumerate(visits)) {
        Operation *op = visit.first;
        for (const Place &pl : placesOf[vi])
            if (pl.root && (pl.unknownIndex || pl.loop) &&
                elementsHold({pl.root, kElementsOffset}, queueObjectTypeOfOp(op)))
                elementKeys.insert({pl.root, kElementsOffset});
    }
    for (auto [vi, visit] : llvm::enumerate(visits)) {
        Operation *op = visit.first;
        Instance *inst = visit.second;
        // A handle may name one of several queues -- loaded from a field or
        // a slot written in more than one place -- and then the access is
        // counted on each of them: a thread too many on a queue it does not
        // touch costs a specialisation, a thread missing from one it does
        // would let a race through.
        llvm::SmallVector<Key, 4> rs;
        const char *why = nullptr;
        const Type queueTy = queueObjectTypeOfOp(op);
        // A place the walk could not name, or named without a queue there,
        // may still be a member of a record reached through a pointer the
        // walk cannot follow: then it is that member of some object of the
        // record (AbstractQueue), which stands for all of them.
        auto unidentified = [&]() {
            if (std::optional<Key> a = abstractKey(op, inst)) {
                if (!llvm::is_contained(rs, *a)) rs.push_back(*a);
                abstractUsed.insert(a->first);
                return;
            }
            why = "the queue object could not be identified";
        };
        for (const Place &pl : placesOf[vi]) {
            if (!pl.root) { unidentified(); if (why) break; continue; }
            // An element of an array of queues: every element, counted
            // together, whichever index this access uses -- `&qs[2]` is one
            // of the elements the others may name.
            const Key ek{pl.root, kElementsOffset};
            if (elementKeys.contains(ek) && elementsHold(ek, queueTy)) {
                if (!llvm::is_contained(rs, ek)) rs.push_back(ek);
                continue;
            }
            if (pl.unknownIndex || pl.loop) { why = "the queue is an element of an array of unknown queues"; break; }
            // A queue is the whole of a global or a slot, or what some
            // constructor call builds; anything else at that place -- a
            // struct whose first member is not the queue, a heap object
            // whose constructor the walk never saw -- is not one.
            const Key k{pl.root, pl.offset};
            if (!isWhole(k, queueTy) && keyType.lookup(k) != queueTy) {
                unidentified();
                if (why) break;
                continue;
            }
            rs.push_back(k);
            // One constructor call that builds this member of several
            // objects has one tag for all, so they are counted together, as
            // the member of any of them; told apart, none would be
            // specialised. A program's own queue has no tag, and what is
            // asked of it is asked of each.
            if (!pl.handed || libraryOp(op)) continue;
            if (auto kc = keyCtors.find(k); kc != keyCtors.end() && kc->second.size() == 1)
                if (Operation *ctor = kc->second.front(); ctorKeys.lookup(ctor).size() > 1)
                    if (std::optional<Key> a = abstractKey(op, inst); a && a->first == ctor) abstractUsed.insert(ctor);
        }
        if (why) { poison(op, why); continue; }
        resolved.push_back({op, inst, std::move(rs)});
    }

    // An array whose elements are counted together takes along every place
    // in it the walk did name: a constructor of `qs[2]` builds one of the
    // elements the others stand for.
    if (!elementKeys.empty()) {
        // Only a queue of the elements' type: another member of the same
        // root -- `struct { queue<int> in; queue<item> st[3]; }` -- is a
        // queue of its own. Decided once, before anything moves, so that
        // the constructors and the accesses of a key go to the same place.
        llvm::DenseMap<Key, Key> moveTo;
        auto decide = [&](const Key &k) {
            if (k.second == kElementsOffset || k.second == kAbstractOffset || moveTo.count(k)) return;
            const Key ek{k.first, kElementsOffset};
            if (!elementKeys.contains(ek)) return;
            const Type t = queueTypeOf(k), et = queueTypeOf(ek);
            if (t && t == et) moveTo[k] = ek;
        };
        for (auto &kv : keyCtors) decide(kv.first);
        for (auto &kv : keyType) decide(kv.first);
        for (const Resolved &r : resolved)
            for (const Key &k : r.rs) decide(k);
        auto into = [&](const Key &k) -> Key {
            auto it = moveTo.find(k);
            return it == moveTo.end() ? k : it->second;
        };
        for (auto &[ctor, ks] : ctorKeys) {
            llvm::SmallSetVector<Key, 2> moved;
            for (const Key &k : ks) moved.insert(into(k));
            ks = std::move(moved);
        }
        for (auto &[k, ek] : moveTo) {
            if (auto it = keyCtors.find(k); it != keyCtors.end()) {
                llvm::SmallVector<Operation *, 2> cs(it->second.begin(), it->second.end());
                keyCtors.erase(k);
                for (Operation *c : cs) keyCtors[ek].insert(c);
            }
            keyType.erase(k);   // of the elements' type, by the choice above
            if (const Instance *ci = keyCtorInst.lookup(k)) {
                auto [it, fresh] = keyCtorInst.try_emplace(ek, ci);
                if (!fresh && it->second != ci) it->second = kAmbiguous;
            }
            keyCtorInst.erase(k);
        }
        for (Resolved &r : resolved) {
            llvm::SmallVector<Key, 4> moved;
            for (const Key &k : r.rs) {
                const Key c = into(k);
                if (!llvm::is_contained(moved, c)) moved.push_back(c);
            }
            r.rs = std::move(moved);
        }
    }

    // Every object a constructor call builds is among those its abstract
    // queue stands for: once that queue is in use, the objects the walk did
    // place under the same constructor are folded into it, or the one
    // constructor would carry two verdicts.
    llvm::DenseMap<Key, Key> folded;
    for (Operation *ctor : abstractUsed) {
        const Key a{ctor, kAbstractOffset};
        for (const Key &k : ctorKeys[ctor])
            if (k != a) folded[k] = a;
        ctorKeys[ctor].clear();
        ctorKeys[ctor].insert(a);
    }
    for (auto &[k, a] : folded) {
        keyCtors.erase(k);
        keyType.erase(k);
    }

    for (Resolved &r : resolved) {
        Operation *op = r.op;
        Instance *inst = r.inst;
        llvm::SmallVector<Key, 4> rs;
        for (const Key &k : r.rs) {
            auto it = folded.find(k);
            const Key c = it == folded.end() ? k : it->second;
            if (!llvm::is_contained(rs, c)) rs.push_back(c);
        }
        for (const Key &root : rs) {
            RootInfo &info = roots[root];
            if (LibraryQueueCall l = libraryOp(op)) {
                libraryKeys.insert(root);
                // A pool the walk places but whose creation is not in
                // sight: it may hold mbufs.
                if (l.kind == LibraryQueueKind::Mempool && !isLibraryCreate(root.first)) mbufPoolKeys.insert(root);
            }
            // An overrunning push (shim/bounded.hpp) takes the oldest item
            // out when the queue is full: its thread is on both sides.
            auto push = dyn_cast<QueuePushOp>(op);
            if (push && push.getOverrun()) {
                SideInfo &also = info.consumers;
                also.threads.insert(inst->thread);
                also.noteCount(*inst);
                Access b = accessOf(op, *inst);
                b.oneOf = rs.size() > 1;
                also.accesses.push_back(b);
                if (inst->threadMult == Mult::Many) also.anyMany = true;
            }
            SideInfo &side = isConsumerOp(op) ? info.consumers : info.producers;
            side.threads.insert(inst->thread);
            side.noteCount(*inst);
            Access a = accessOf(op, *inst);
            a.oneOf = rs.size() > 1;
            // Credit the thread to its loop only when that run of the loop
            // belongs to the constructor of the object it touches: for an
            // abstract queue, the captured `this` is that run's; for a
            // placed one, the run is the one that built the queue, or the
            // run that built it called the loop's function (countVia), or
            // the constructor is in a function the loop's function calls
            // and ran once, in the one call of it there (ctorRunBy), or
            // neither function calls the other, where no choice is made at
            // construction.
            if (Operation *loop = inst->countLoop) {
                const Instance *holder = inst->countLoopInst;
                bool credited = false;
                if (abstractKeys.count(root)) {
                    credited = sameObject(op, inst, holder, root.first);
                } else {
                    auto loopFn = loop->getParentOfType<cir::FuncOp>();
                    bool ctorInLoopFn = false;
                    if (auto kc = keyCtors.find(root); kc != keyCtors.end())
                        for (Operation *c : kc->second)
                            if (c->getParentOfType<cir::FuncOp>() == loopFn) ctorInLoopFn = true;
                    const Instance *built = keyCtorInst.lookup(root);
                    const bool builtOnce = built && built != kAmbiguous;
                    // A constructor in a function the loop's function calls.
                    Operation *below = nullptr;
                    unsigned ctors = 0;
                    if (auto kc = keyCtors.find(root); kc != keyCtors.end())
                        for (Operation *c : kc->second) {
                            ++ctors;
                            auto cf = c->getParentOfType<cir::FuncOp>();
                            loopFn.walk([&](cir::CallOp call) {
                                if (cf != loopFn && lookupCallee(call) == cf) below = c;
                            });
                        }
                    if (ctorInLoopFn) {
                        credited = builtOnce && built == holder;
                    } else if (builtOnce && holder && holder->site && built == holder->parent) {
                        // The loop one call down from the run that built
                        // the queue: the count is what that call passes.
                        credited = true;
                        a.countVia = cir::CallOp(holder->site).getOperation();
                    } else if (below) {
                        // The queue built one call down from the loop's
                        // function: by the one constructor, run once, in
                        // the call the specialisation pass redirects.
                        credited = ctors == 1 && builtOnce && ctorRunBy(below, holder);
                    } else {
                        credited = true;
                    }
                }
                if (credited) a.countLoop = loop;
            }
            side.accesses.push_back(a);
            if (inst->threadMult == Mult::Many) side.anyMany = true;
            opRoots[op].insert(root);
        }
    }

    addPoolsInitialisedLater(objectPools.getArrayRef());
    // Each unresolved free is a put, on its thread, into one of the pools
    // that may hold mbufs: counted on every one, as one of several, so it
    // can make a side many but never proves it.
    for (const UnresolvedPut &u : unresolvedPuts)
        for (const Key &k : mbufPoolKeys) {
            SideInfo &side = roots[k].producers;
            libraryKeys.insert(k);
            side.threads.insert(u.inst->thread);
            side.noteCount(*u.inst);
            Access a = accessOf(u.op, *u.inst);
            a.oneOf = true;
            a.poolWhy = u.why;
            side.accesses.push_back(a);
            if (u.inst->threadMult == Mult::Many) side.anyMany = true;
        }

    remarks += walk.remarks();

    // Two different failures, and telling them apart is the difference
    // between "this program is beyond me" and "this program is too big",
    // which call for different work. One message hid that.
    if (walk.capExceeded()) {
        module.emitRemark() << "wtc: gave up after " << ThreadInstanceWalk::kInstanceCap
                            << " function instances; every queue is unknown";
        ++remarks;
    }
    // Before the remarks below: it may leave an access with no type.
    poisonAddressTakenLibraryOps();
    poisonUnmodelledMempoolCalls();
    poisonUnreachedOps();
    poisonAddressTakenShimOps();
    poisonEscapes();
    if (globalPoison) {
        module.emitRemark() << "wtc: an unresolvable queue access had no type to attribute it to; "
                               "every queue is unknown";
        ++remarks;
    }
    writeVerdicts(walk.capExceeded());
    markSharedCopies();
    sets.reset();
    markAllAnalysesPreserved();
}

} // namespace

namespace mlir::wtc {
    void registerQueueOwnershipAnalysisPass() {
        PassRegistration<QueueOwnershipAnalysisPass>();
    }
}
