// Which loops plainly wait for another thread, and which are sure to end. For
// a consumer that is to run on its producer's thread (FusionReport.cpp). A
// wait that is not seen here is ended when the program runs (runtime/fuse.hpp).
#pragma once

#include "WTC/Transforms/PathFields.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

namespace mlir::wtc {

bool isLoop(Operation *op);

// A loop with no fixed count. The library's assertions are
// do { ... } while (false).
bool goesRound(Operation *op);

// Whether a function's jumps make no loop: all go to one label, on ahead, or
// from the one branch of an if to the other.
bool jumpsOnce(Operation *f);

// A call that comes back with a lock held.
bool takesLock(cir::FuncOp f);

class WaitLoops {
public:
    explicit WaitLoops(PathFields &pf) : pf(pf) {}

    // Whether a way out of the loop asks an atomic, a volatile or a lock, as
    // far as is seen at a glance.
    bool waits(Operation *loop);

    // Whether something in here may bring another thread's word: an atomic, a
    // volatile, a lock, or a call of a function that is not read. Without a
    // data race nothing else does, so a loop without one waits for nobody.
    bool hears(Operation *op);

    // Whether a loop is sure to end: it goes on only while something it
    // counts by itself, in every round, is short of what stays the same.
    static bool ends(Operation *loop);

    // Whether the thread yields or sleeps somewhere in here.
    bool rests(Operation *op);
    // Whether it comes to, each time or after some tries.
    bool comesToRest(Operation *root);

private:
    PathFields &pf;
    llvm::DenseMap<Operation *, bool> restsMemo, comesToRestMemo, asksMemo, hearsMemo;
    bool asksOthers(cir::FuncOp g);
    bool asksOthers(cir::CallOp c);
};

}  // namespace mlir::wtc
