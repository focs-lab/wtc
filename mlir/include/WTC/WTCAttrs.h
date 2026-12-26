#ifndef WTC_WTCATTRS_H
#define WTC_WTCATTRS_H

#include "mlir/IR/Attributes.h"
#include "mlir/IR/BuiltinAttributes.h"

#include "WTC/WTCDialect.h"

#include "WTC/WTCEnums.h.inc"

#define GET_ATTRDEF_CLASSES
#include "WTC/WTCAttrs.h.inc"

namespace mlir::wtc {

// The discardable attribute the analysis leaves on a queue's root operation
// and the specialisation pass reads. The root is the cir.global or the
// cir.alloca that is the queue, or, for a queue that is a member of a
// struct or a heap object, the one constructor call that builds it.
inline constexpr llvm::StringLiteral kTopologyAttrName = "wtc.topology";
// On a constructor call that is a queue's root, the name the analysis gives
// that queue in its remarks ("@c.q"), for the passes after it.
inline constexpr llvm::StringLiteral kQueueNameAttrName = "wtc.queue_name";
// Left by the specialisation pass on a root it rewrote.
inline constexpr llvm::StringLiteral kSpecializedAttrName = "wtc.specialized";
// The number the ownership analysis gives each queue, on its root, in
// discovery order; an operation that can only act on that
// queue carries the same number in its queue_id.
inline constexpr llvm::StringLiteral kQueueIdAttrName = "wtc.queue_id";
// On an operation that may act on any of several queues -- through a
// parameter that different callers bind to different queues, or a field
// written with more than one -- their numbers, so that a pass can charge
// the operation to each of them rather than to none.
inline constexpr llvm::StringLiteral kQueueIdsAttrName = "wtc.queue_ids";
// Left by the borrow analysis on an spsc queue root whose every pop only
// borrows its element (WTCBorrowAnalysis.cpp).
inline constexpr llvm::StringLiteral kBorrowedAttrName = "wtc.borrowed";
// For a side of a queue whose threads are all started by one counted loop
// (countedLoop in Transforms/Utils.h), so that the side has one thread
// exactly when the loop runs at most once: on the queue's root, the number
// of that loop, which carries the same number in kSpawnLoopAttrName. The
// topology beside them is what holds whatever the loop's count.
inline constexpr llvm::StringLiteral kProducersLoopAttrName = "wtc.producers_loop";
inline constexpr llvm::StringLiteral kConsumersLoopAttrName = "wtc.consumers_loop";
inline constexpr llvm::StringLiteral kSpawnLoopAttrName = "wtc.spawn_loop";
// For such a side whose loop is in a function the one that builds the
// queue calls (a thread pool's create function), on the root: the number
// of that call, which carries the same number in kSpawnViaAttrName. The
// loop's bound is a parameter of its function, and the count is the value
// the call passes for it.
inline constexpr llvm::StringLiteral kProducersViaAttrName = "wtc.producers_via";
inline constexpr llvm::StringLiteral kConsumersViaAttrName = "wtc.consumers_via";
inline constexpr llvm::StringLiteral kSpawnViaAttrName = "wtc.spawn_via";

// On the calls --wtc-fuse rewrites (docs/fuse.md): "pop", "look" (the consumer
// asks the queue something else), "spawn" and others (WTCFuse.cpp).
inline constexpr llvm::StringLiteral kFuseAttrName = "wtc.fuse";
// On its pops and looks: the queue's class, to find the queue's address by.
inline constexpr llvm::StringLiteral kFuseQueueAttrName = "wtc.fuse_queue";
// On its pushes and its spawn: which of the fused queues it is. A push to one
// may be a look of another's consumer.
inline constexpr llvm::StringLiteral kFuseWhichAttrName = "wtc.fuse_which";
// On the module, once --wtc-fuse has fused a consumer: two of its threads run
// on one by turns.
inline constexpr llvm::StringLiteral kFusedAttrName = "wtc.fused";
// On a queue's root, how many threads each side stands for, as a Count
// reads it back (WTC/Progress.h): "1", "4", "nthreads", "unbounded".
// Absent means unknown, which is unbounded.
inline constexpr llvm::StringLiteral kProducersCountAttrName = "wtc.producers_count";
inline constexpr llvm::StringLiteral kConsumersCountAttrName = "wtc.consumers_count";
// On a function that builds a queue, or starts a queue's threads in a loop,
// and does so for other files of the program as well: an inline function or
// a template instance, of which the linker keeps one copy for all, or one
// that builds the queue in an object its caller hands it. What is done to
// this copy is done to the queues of the others.
inline constexpr llvm::StringLiteral kSharedCopyAttrName = "wtc.shared_copy";
// On a function of the program's that another file may call by its name.
inline constexpr llvm::StringLiteral kCalledElsewhereAttrName = "wtc.called_elsewhere";

} // namespace mlir::wtc

#endif // WTC_WTCATTRS_H
