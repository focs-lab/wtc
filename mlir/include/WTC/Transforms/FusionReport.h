#pragma once

// Could the consumer of a queue run on its producer's thread?
//
// An event that crosses a queue pays for the crossing. Where the consumer
// has little to do, calling it in place of the push is quicker, if the
// program can stand it. For one queue this says what is in the way, as far
// as the module shows it, for a person to read; nothing is rewritten.
//
// Two answers. In the way: the two threads merged would not do what the
// program does now. To look at: something the analysis found and cannot
// judge. "Found nothing" is no proof; docs/fusion-report.md says what is
// not read.
//
// Merged, the two are one thread, so what the producer and the consumer
// share between them is no concern. What a third thread sees is.

#include "WTC/Transforms/PathFields.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"

#include "llvm/ADT/SmallVector.h"

#include <string>

namespace mlir::wtc {

// An operation on a queue and the calls that lead to it on its thread: the
// operation itself, then the call of the function it is in, and so on up to
// the function the thread starts in (`entry`).
struct FusionAccess {
    Operation *op;
    unsigned thread;
    llvm::SmallVector<Operation *, 4> chain;
    cir::FuncOp entry;
    // The thread certainly exists and certainly gets here, at this queue.
    bool certain = false;
};

struct FusionQueue {
    std::string label;
    Operation *at;  // where the queue is made
    llvm::SmallVector<FusionAccess> pushes, pops;
    unsigned producers = 0, consumers = 0;  // threads: 0, 1, 2 for many
    bool known = false;                     // no access is missing
    // One allocation makes several of them, or all of a class count as one:
    // the counts are of all together.
    bool several = false;
};

// Reports on queues[i]; the others are what the producer's thread may be
// the consumer of.
void reportFusion(ModuleOp module, llvm::ArrayRef<FusionQueue> queues, size_t i, PathFields &fields);

}  // namespace mlir::wtc
