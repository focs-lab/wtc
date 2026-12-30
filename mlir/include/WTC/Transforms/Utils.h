#pragma once

#include "WTC/Progress.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringRef.h"

#include <optional>

namespace mlir::wtc {

// The shim functions, recognised by the annotation strings the headers in
// shim/ carry -- and the handful of standard entry points that mean the
// same thing in code nobody wrote for us. A program that starts its threads
// with pthread_create says exactly what wtc::spawn says; refusing to read
// it would mean the analysis knows a program has threads but not where they
// begin, which is what an amalgamated memcached showed: with no spawn in
// sight, the start-up phase collapses and the option parsing pairs against
// every worker.
enum class SemanticOpKind {
    Unknown,
    ThreadSpawn,
    QueueConstruction,
    QueuePush,
    // The pushes of a bounded queue (shim/bounded.hpp): one that waits while
    // the queue is full, one that answers whether it appended, one that
    // overruns the oldest item.
    QueuePushWait,
    QueueTryPush,
    QueuePushOverrun,
    // A run of pushes from, or pops into, a ring of the calling thread's
    // (shim/c_queue.h): what a C program's batched enqueue and dequeue
    // become.
    QueuePushBatch,
    QueuePopBatch,
    QueueTryPop,
    QueueTryPopInto,
    QueuePopWait,
    QueuePopWaitFor,
    QueueBatchBegin,
    QueuePushDeferred,
    QueueBatchEnd,
    // The recycling of a bounded queue of pointers' objects (shim/bounded.hpp):
    // the filling of its pool, and what the recycling pass puts in place of
    // the producer's allocation and the consumer's deallocation. Calls, not
    // dialect operations; named here so that every pass reads them as the
    // shim's own functions, as the batch's are.
    QueueRecycleFill,
    QueueRecycleTake,
    QueueRecycleGive,
    MutexLock,
    MutexUnlock,
    MutexBatchBegin,
    MutexBatchStep,
    MutexBatchEnd,
};

// The module's symbols by name, for as long as this lives, during which no
// symbol is added, renamed or erased: an analysis's run. MLIR reads the
// module from its beginning for each name it is asked, and the passes ask
// for the callee of every call: on a program of 31 files that was nine
// tenths of an analysis. symbolIn and symbolFrom, and what is built on
// them, read the table of the innermost one alive on this thread, and
// without one the module.
class SymbolNames {
public:
    explicit SymbolNames(ModuleOp module);
    ~SymbolNames();
    SymbolNames(const SymbolNames &) = delete;
    SymbolNames &operator=(const SymbolNames &) = delete;

private:
    friend Operation *symbolNamed(ModuleOp module, StringAttr name);
    ModuleOp module;
    llvm::DenseMap<StringAttr, Operation *> ops;
    const SymbolNames *outer;
};
Operation *symbolNamed(ModuleOp module, StringAttr name);
template <class Op>
Op symbolIn(ModuleOp module, StringAttr name) { return dyn_cast_or_null<Op>(symbolNamed(module, name)); }
template <class Op>
Op symbolIn(ModuleOp module, llvm::StringRef name) {
    return symbolIn<Op>(module, StringAttr::get(module.getContext(), name));
}
template <class Op>
Op symbolIn(ModuleOp module, FlatSymbolRefAttr name) { return symbolIn<Op>(module, name.getAttr()); }
// The symbol a use in `from` names.
template <class Op>
Op symbolFrom(Operation *from, StringAttr name) {
    auto module = dyn_cast<ModuleOp>(from);
    if (!module) module = from->getParentOfType<ModuleOp>();
    return module ? symbolIn<Op>(module, name) : Op();
}
template <class Op>
Op symbolFrom(Operation *from, FlatSymbolRefAttr name) { return symbolFrom<Op>(from, name.getAttr()); }

// The callee of a direct call, or null for an indirect call or an
// unresolvable symbol. A call of an alias is a call of its aliasee,
// unless the alias is weak (interposable): the link may replace it.
cir::FuncOp lookupCallee(cir::CallOp op);

// Whether a call is part of the implementation of an operation of a
// lifted queue (shim/lifted.hpp): it sits in a function annotated
// wtc_lifted_* and calls a function that is not one. wtc::lifted's own
// functions are the queue's operations; the wtc::queue calls inside them
// implement those and are neither raised nor counted again. The same goes
// for the calls in the shim's entry points for one implementation
// (wtc_impl_<implementation>_<operation>, shim/queue.hpp).
bool insideLiftedRuntime(cir::CallOp op);

// Whether a function is one of the shim's entry points for one
// implementation (annotated wtc_impl_*): there for the lowering to call
// (LowerWTCToCIR.cpp), and before that called by nothing, although
// llvm.compiler.used names it.
bool isEntryPoint(cir::FuncOp f);

bool hasAnnotation(cir::FuncOp funcOp, StringRef annotation);

// Whether a function's last parameter is an rvalue reference: push and
// push_deferred each come in a copying and a moving overload, which CIR
// types alike (both are pointers), so the mangled name is what tells them
// apart. A push by rvalue must stay one whatever function it becomes: the
// copying overload would copy from an object the program has given up,
// and the moving one would empty an object the program still uses.
bool takesRvalue(cir::FuncOp f);

// A symbol as the front end mangled it. wtc-link adds .uN to what a second
// file has of its own under a name of the first, and the demangler finds no
// function in that.
std::string mangledName(StringRef symbol);

// Whether a value of type `t` holds an object of type `of` by value: is
// one, or has one as a member, a base or an element, at any depth. Holding
// by value is acyclic and an incomplete record ends the walk, so no depth
// limit is needed, and none is applied: a limit would answer one way or
// the other for a type nested deeper than it, and either answer is wrong
// for some question asked of it.
bool holdsByValue(mlir::Type t, mlir::Type of);

SemanticOpKind getSemanticKind(cir::FuncOp funcOp);

// Which recycling hook of a bounded queue of pointers the function is
// (QueueRecycleFill, QueueRecycleTake or QueueRecycleGive), if it is one.
// The progress check and the composition of a path's progress answer for
// the hooks themselves, as for a wtc operation, and do not walk into them.
std::optional<SemanticOpKind> recycleHook(cir::FuncOp f);

// Queues of libraries the analysis has a model of, read from the callee's
// name: DPDK's rte_ring and rte_mempool, and the single-producer
// single-consumer queues of rigtorp (SPSCQueue), folly
// (ProducerConsumerQueue), boost (lockfree::spsc_queue) and moodycamel
// (ReaderWriterQueue, BlockingReaderWriterQueue). Their threads are counted
// like a shim queue's and what they declare is checked; nothing about them
// is rewritten. A model is a reading of the library's API, stated as such:
// the method names in Utils.cpp, and DPDK's naming, in which an
// rte_ring_sp_* or rte_ring_sc_* call is the single-thread form of its
// side whatever the ring's flags say, rte_ring_mp_* and rte_ring_mc_* the
// multi-thread form, and the rest follow the flags. A mempool is a queue
// of free objects: a put (rte_mempool_put*, an mbuf's free) pushes, a get
// (rte_mempool_get*, an mbuf's allocation) pops, and its ops -- named, or
// chosen by its flags -- declare the sides.
enum class LibraryQueueRole {
    None,
    Create,     // rte_ring_create, rte_mempool_create: the result is the queue
    Construct,  // a constructor, rte_ring_init, rte_mempool_set_ops_byname: an operand is the queue
    Push,
    Pop,
};
// What decides how many threads a call may share its side with.
enum class LibraryQueueSync {
    ByType,   // a single-producer single-consumer class: one each
    ByFlags,  // rte_ring_enqueue, rte_mempool_put and the like: the queue's flags or ops
    Single,   // rte_ring_sp_*, rte_ring_sc_*: one, whatever the flags
    Multi,    // rte_ring_mp_*, rte_ring_mc_*: any number
};
// Which library a function is of.
enum class LibraryQueueKind { Class, Ring, Mempool };
// How a free reaches the pool it puts into, when the pool is not an
// operand but the `pool` field of the mbuf it is handed.
enum class MbufFree {
    None,      // the queue is the operand
    Own,       // rte_mbuf_raw_free: the mbuf's own pool, one segment
    Chain,     // rte_pktmbuf_free and the like: the pools of every segment
               // of the chain, and of a buffer an indirect mbuf is attached to
    Attached,  // rte_pktmbuf_detach: the pool of the buffer it is attached to
};
// A function as the model reads it. `member` is set for every function of
// a modelled class or of DPDK's ring, mempool and mbuf libraries, whatever
// its role: its body is the library's, not the program's.
struct LibraryQueueFunction {
    LibraryQueueRole role = LibraryQueueRole::None;
    LibraryQueueSync sync = LibraryQueueSync::ByType;
    LibraryQueueKind kind = LibraryQueueKind::Class;
    unsigned queueArg = 0;               // the queue, counted over the source's arguments
    std::optional<unsigned> flagsArg;    // a ring's or a mempool's flags, at its creation
    std::optional<unsigned> opsArg;      // a mempool's ops, by name
    MbufFree viaMbuf = MbufFree::None;   // the queue argument is an mbuf (or an array of them)
    bool returnsMbuf = false;            // hands back an mbuf taken from the queue argument
    // A function of DPDK's mempool or mbuf library that the model does not
    // read and does not know to be inert: handed a pool or an mbuf, it may
    // put or get, so every pool is unknown (QueueOwnershipAnalysis).
    bool unmodelled = false;
    bool member = false;
    // A class whose type declares one side only (NamedQueue).
    bool manyProducers = false, manyConsumers = false;
    explicit operator bool() const { return role != LibraryQueueRole::None; }
};
// A queue class of the program's own, that the user names: the class as
// demangled, without template arguments (spaces do not count), the member functions that push and
// those that pop, and which side is one thread's.
struct NamedQueue {
    std::string cls;
    std::vector<std::string> pushes, pops;
    bool oneProducer = true, oneConsumer = true;
};
// Read from `Class:push[,push...]:pop[,pop...][:spsc|mpsc|spmc]`, several
// separated by `;`. The error, or none.
std::optional<std::string> parseNamedQueues(llvm::StringRef text, std::vector<NamedQueue> &out);
// What the user named and no function in the module bears: a class, or the
// functions of one side. Nothing is then checked where the user asked for a
// check, so it is to be reported; `nothing` when that is so of the class or
// of a whole side, and not of one name beside others that are found. A
// member function nothing uses is not in a module, so it looks the same as
// one that does not exist.
struct NamedQueueGap {
    std::string what;
    bool nothing = true;
    std::vector<std::string> notes;  // what is there that may have been meant
};
std::vector<NamedQueueGap> namedQueueGaps(ModuleOp module, llvm::ArrayRef<NamedQueue> named);
// Read from the name each time it is asked; a pass that asks often keeps
// its own answers (QueueOwnershipAnalysis does, per run).
LibraryQueueFunction libraryQueueFunction(cir::FuncOp f, llvm::ArrayRef<NamedQueue> named = {});
// The same for one call, with the operands counted over all of the call's.
struct LibraryQueueCall {
    LibraryQueueRole role = LibraryQueueRole::None;
    LibraryQueueSync sync = LibraryQueueSync::ByType;
    LibraryQueueKind kind = LibraryQueueKind::Class;
    unsigned queueOperand = 0;           // unused for Create
    std::optional<unsigned> flagsOperand;
    std::optional<unsigned> opsOperand;
    MbufFree viaMbuf = MbufFree::None;
    bool returnsMbuf = false;
    bool manyProducers = false, manyConsumers = false;
    explicit operator bool() const { return role != LibraryQueueRole::None; }
};
LibraryQueueCall libraryQueueCall(cir::CallOp call, const LibraryQueueFunction &callee);
LibraryQueueCall libraryQueueCall(cir::CallOp call);
// DPDK's mbuf calls that make one mbuf reach another's pool: a chain
// (rte_pktmbuf_chain) or an indirect mbuf (rte_pktmbuf_attach,
// rte_pktmbuf_attach_extbuf, rte_pktmbuf_clone). A free then puts into
// more pools than the one the mbuf was taken from.
bool isMbufLinkFunction(llvm::StringRef name);

// Whether operand `idx` of the call is the hidden return slot the calling
// convention inserts for a non-trivial return type. ClangIR marks it with
// the `llvm.sret` argument attribute on the call site and on the callee;
// both are consulted so that hand-written IR may omit the call-site copy.
bool hasSretArg(cir::CallOp op, unsigned idx);

// 1 if operand 0 is a return slot, else 0: the index of the first operand
// that is an argument the source program wrote.
unsigned firstRealOperand(cir::CallOp op);

// For a call that starts a thread: the operand holding the entry function,
// and the operand holding the first argument passed to it. The two spellings
// disagree -- wtc::spawn(entry, args...) puts the entry first, while
// pthread_create(&tid, attr, entry, arg) puts it third -- so every caller
// asks rather than assuming.
unsigned spawnEntryOperand(cir::CallOp op);
unsigned spawnFirstArgOperand(cir::CallOp op);

// A function-typed operand (a thread entry point, say) traced through casts
// to the cir.get_global that names it, resolved to the function, that of an
// alias to its aliasee. Null if the trail does not end at a named function.
cir::FuncOp resolveFunctionOperand(Value v);

// One address an operation reads or writes through: a plain load or store,
// an atomic read-modify-write, exchange or compare-exchange, a bit-field
// access, or either end of a cir.copy. `type` is what is read or written
// there, which sizes the access. A review found both layout passes
// accepting loads and stores only, so the textbook pair of atomic counters
// -- two threads, two fetch-adds, one line -- was invisible to them.
struct MemoryAccess {
    Value addr;
    Type type;
    bool isWrite;
};

// Every address `op` touches, in `out`; nothing for an operation that
// touches no memory. A read-modify-write counts as a write: it is the
// write that moves the line.
void memoryAccesses(Operation *op, llvm::SmallVectorImpl<MemoryAccess> &out);

// Whether a call allocates an object the program then owns: malloc,
// calloc, aligned_alloc, memalign, operator new; posix_memalign is named
// too, though its buffer leaves by an out-parameter and is not followed.
// realloc is not one: its result replaces an older object, and the slot
// that receives it has two stores anyway. Such a call is the root of the
// object it returns, the way a cir.global or a cir.alloca is: an identity
// for "the object allocated here", standing for every object the site
// allocates when the site runs more than once.
bool isAllocator(cir::FuncOp f);

// Which allocator memory comes from, so that it goes back to the same one:
// the C library's (malloc, calloc, aligned_alloc, memalign, posix_memalign;
// free), the replaceable global operator new and delete, scalar or array,
// plain or aligned (with or without nothrow, sized or not), and DPDK's heap
// (rte_malloc and its forms; rte_free). Memory from one kind given to
// another's deallocation is undefined behaviour. Other is an allocator
// whose object goes back some other way (a ring, a mempool), None anything
// that allocates nothing.
enum class AllocKind { None, Malloc, New, NewArray, NewAligned, NewArrayAligned, Rte, Other };

// The kind of memory a call to f hands out, by f's name; None when f does
// not allocate. realloc is None: it replaces an object rather than making
// one, and is neither a fresh allocation nor only a deallocation.
AllocKind allocationKind(cir::FuncOp f);
// The kind of memory a call to f gives back to its allocator; None when f
// frees nothing. A placement operator delete, which runs when a placement
// new throws and frees nothing, is None.
AllocKind deallocationKind(cir::FuncOp f);
inline bool isDeallocator(cir::FuncOp f) { return deallocationKind(f) != AllocKind::None; }

// Functions without a body here that read and write only the memory they
// are handed, and do nothing else: no input or output, no allocation, no
// waiting. One list for every pass that asks; each adds what its own
// question also allows (the walk: functions that write no object it
// tracks; the lock batching: the allocator, which cannot wait for a mutex
// the program holds).
bool touchesOnlyItsArguments(cir::FuncOp f);

// Whether some assembly, in a function or at file scope, names a symbol: it
// may then read, write or hand out what the symbol names, and no operation
// shows it.
bool namedByAssembly(ModuleOp module, StringRef symbol);
// The text of all of it, a line each, for a client that asks of many
// symbols (assemblyNames): each question above reads the whole module.
std::string assemblyOf(ModuleOp module);

// A function of the runtime of lifted C queues (shim/c_queue.h), or one of
// the typed functions through which a lifted struct calls it, by its name
// (wtc_c_queue_*): it acts on the queue object and the rings it is handed
// and on nothing else of the program's, so handing it a queue is no escape.
bool isCQueueRuntime(cir::FuncOp f);

// The alignment the allocator guarantees for a site's result, when the
// call says it: aligned_alloc, memalign and posix_memalign with a constant
// alignment operand. Nothing for malloc, calloc and new, whose guarantee is
// the platform's.
std::optional<uint64_t> allocationAlignment(cir::CallOp call);

// The allocator call a call hands back: the call itself when its callee is
// an allocator, else the one allocator call every return of the callee's
// body hands back, through further such wrappers (Phoenix's CALLOC, any
// checked malloc, with or without a null on its failure path). Null when
// the callee is neither, returns from two sites, or returns anything else.
cir::CallOp allocationBehind(cir::CallOp call);
// Every allocation a call may hand back, when each of its returns hands
// back an allocation or a null: one site for a checked wrapper, several for
// a constructor that picks between allocators; empty when some return
// hands back anything else.
llvm::SmallVector<cir::CallOp, 4> allocationsBehind(cir::CallOp call);

// Walks backward from v through the casts under which it still names the
// same object -- bitcast, array-to-pointer decay, and the single-operand
// form of builtin.unrealized_conversion_cast -- to whatever value is no
// longer such a cast. A pointer made from an integer stops the walk.
// Purely local, single-value tracing.
Value traceToLocalRoot(Value v);

// traceToLocalRoot plus one more rule, the one real compiler output needs:
// a load from a stack slot that is written exactly once, in the same block
// as the slot and before every load, continues from the stored value. That
// is the shape every parameter and local pointer takes at -O0 and -O1:
//
//     %p = cir.alloca "p"
//     cir.store %arg, %p
//     ...
//     %v = cir.load %p
//
// Anything else (two stores, the slot's address escaping) stops the walk,
// and the caller treats the result as unresolved, which is the safe answer.
Value traceToRoot(Value v);

// Whether a stack slot's address goes anywhere but its own loads and
// stores: stored as a value, passed to a call, or used by anything but a
// cast, member or element step that itself goes nowhere else. Out of
// budget counts as escaping.
bool addressEscapes(cir::AllocaOp slot);

// The functions an indirect call may reach: the one a function's address
// names, or every function handed in for the parameter the call goes
// through, at every direct call of the enclosing function when that
// function has internal linkage. Empty when any of that is unknown, when
// the enclosing function can be called from another translation unit, or
// when its own address is taken.
llvm::SmallVector<cir::FuncOp, 4> indirectCallees(cir::CallOp call);

// Every call to a shim queue constructor, keyed by the object it constructs:
// a cir.global, or a cir.alloca, reached from the constructor's `this`
// through traceToRoot. Constructors whose object is anything else are left
// out, so a queue missing from the map has no constructor this can name.
llvm::DenseMap<Operation *, llvm::SmallVector<cir::CallOp, 2>>
collectQueueConstructors(ModuleOp module);

// A loop whose number of iterations the program can compute before it
// runs: `for (i = first; i < bound; ++i)`, or `<=`, where i is a slot that
// only the loop's step writes, by one, and the bound is loaded from a
// global or a stack slot in the condition each time round. Whether the
// bound can change while the loop runs is not judged here; the caller that
// computes the count elsewhere has to establish that.
struct CountedLoop {
    cir::ForOp loop;
    cir::LoadOp bound;      // the condition's load of the bound
    int64_t first = 0;      // what i is set to just before the loop
    bool inclusive = false; // i <= bound
};
std::optional<CountedLoop> countedLoop(cir::ForOp loop);

// The constant a variable is set to before a loop: by the nearest store to
// it before the loop, in the loop's block or that of a scope around it, with
// nothing in between that writes it. Nothing when there is none.
std::optional<int64_t> constantBefore(Operation *loop, cir::AllocaOp slot);

// How many times a loop's body runs at most: for a counted loop whose bound
// is a constant, that number (bound - first, plus one when inclusive, zero
// when negative); for one whose bound is a variable (countedLoop), the
// variable, by name, as a symbolic count; for any other loop, unbounded.
// The loop may leave earlier, so the count is an upper bound.
Count loopTrips(cir::ForOp loop);

// Whether the queue whose root this is was found spsc, or would be once each
// counted loop recorded on it (kProducersLoopAttrName, kConsumersLoopAttrName)
// runs at most once: every side with many threads has its loop recorded.
bool spscWhenLoopsRunOnce(Operation *root);

// Whether a call of the shim's queue constructor passes a topology tag, as
// its second operand: queue(topology), or queue(topology, wait_policy),
// whose policy the analyses leave alone, or wtc::lifted_bounded's
// construct(at, topology, capacity, overrun).
bool takesTopologyTag(cir::CallOp ctor);

// The topology tag a queue's one constructor passes, if it is a constant;
// nullopt when there is not exactly one constructor that takes a tag
// (takesTopologyTag), or its tag is not a constant.
std::optional<int64_t> constructorTag(llvm::ArrayRef<cir::CallOp> ctors);

}
