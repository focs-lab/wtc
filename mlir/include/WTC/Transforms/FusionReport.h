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
    // Certain but for a call through a pointer on the way, which may call
    // another function.
    bool perhaps = false;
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
    // The call in the program's own code that starts the consumer's
    // std::thread, where it runs once; null otherwise.
    Operation *spawn = nullptr;
    // --fuse names it: its consumer runs on top of a push to it.
    bool fused = false;
};

// What --fuse asks of a queue the report has looked at.
struct FusionAnswer {
    unsigned inTheWay = 0;
    // What the runtime cannot make good, in words, and where: the consumer
    // names what belongs to its thread, or may take a lock where it cannot be
    // taken to its own (runtime/fuse.hpp).
    std::string refused;
    Operation *refusedAt = nullptr;
    // What else the consumer does to the queue: asks whether it is empty,
    // or reads a member of it.
    llvm::SmallVector<Operation *> looks;
    // The consumer's loops that may be waits, and the labels and functions it
    // comes back to: there it may be asked to go to its own thread.
    llvm::SmallVector<Operation *> rounds;
    // It calls code of another object, or is linked with some, which may keep
    // things of the thread it is called on: it is not asked to.
    bool stays = false;
    // What it does to other queues of WTC's own. Their code may be in the
    // midst of something of its thread's.
    llvm::SmallVector<Operation *> guards;
    Type queue;  // the queue's class
};

// The queues an operation reaches, of the class `queue`: by the address
// itself, that of a base or a member of it.
llvm::SmallVector<Value, 2> queuesReached(Operation *op, Type queue);

// How a call on the queue says whether it found something.
struct FusionAsk {
    // What it returns, as a truth, or its contrary; a number of elements.
    enum Kind { Unsaid, True, False, Count, Optional } kind = Unsaid;
    bool stays = false;  // it shows the element, and leaves it there
    bool takes = false;  // it says nothing at all, so there was one
    Value optional;       // where the std::optional is, once the call is made
    uint64_t engaged = 0; // bytes from there to its flag
    Operation *after = nullptr;  // the operation after which it can be read
};
FusionAsk fusionAsk(cir::CallOp call, bool pop);

// Of a push to or a pop from a wtc::queue: the object, as the program's own
// code has it.
Value ownQueue(Operation *op);

// Reports on queues[i], and with `fuse` answers what --fuse asks beyond
// inTheWay; the others are what the producer's thread may be
// the consumer of. `linked`: with code that is not the languages' own.
FusionAnswer reportFusion(ModuleOp module, llvm::ArrayRef<FusionQueue> queues, size_t i, PathFields &fields, bool fuse,
                          bool linked);

}  // namespace mlir::wtc
