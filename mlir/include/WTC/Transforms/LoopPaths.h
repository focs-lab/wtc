#pragma once

// Why a loop, or a recursion, goes round again.
//
// A retry and a spin look alike: both read an atomic, decide, and start
// over. What tells them apart is why each way round is taken. A retry goes
// round only because another thread did something since it last looked: if
// every other thread stops, it leaves. A wait goes round because another
// thread has not done something yet: if every other thread stops, it stays.
//
// So the ways round are read one by one. The code of one iteration is
// followed along each of its paths, its values kept as expressions over
// what the iteration started with and what it read, and each path that
// comes round again must hold a reason to be finite:
//
//   changed   it saw another thread change a location: a compare-and-swap
//             failed whose expected value is, unmodified, the value just
//             read from the same location; or two reads of one location
//             gave different values (a hazard pointer published, then its
//             source read again);
//   helped    it tried to move a location on along a chain of links, from
//             the node it read there to a link it read in that node and
//             found not null (a Michael-Scott queue's tail). Whether it
//             moved it or another thread did, the location is one link
//             further on, and a chain grows only by other threads'
//             finished operations;
//   counted   it moved a variable of its own on by a constant step, or one
//             it found to be at least one, towards a bound that does not
//             change, or down to zero, and would leave there (a bounded
//             spin). The variable must be able to get there: a byte
//             counted to 1000 starts again at 256;
//   walked    it moved a pointer of its own on along a chain of links, and
//             leaves at a null.
//
// The two that follow a chain hold only for a way round that looks for
// nothing but the chain's end. One that would have left on something else,
// had it been otherwise (a slot that is free), goes round for that; and
// the links do not say whether the last is null or leads back to the
// first. Round a circle such a search waits for the slot, so it is a wait
// here. Counted by the number of slots, it is finite. A walk may look for a
// key as well, which its nodes were made with and keep (setOnce): nobody
// waits for one to change.
//
// With a path that has none, the loop waits. With only counted and walked
// paths it is finite by itself; with the others it is lock-free: each time
// round, somebody made progress.
//
// A value read in the previous iteration counts as just read (a failed
// compare-and-swap leaves the value it found for the next try), and an
// older one does not: a pair of iterations is followed, the first from a
// state of which nothing is known, so what holds of the pair holds of any
// two in a row. A write of the loop's own to a location forgets what was
// read there, unless it wrote back the value read.
//
// Taken on trust, and listed in docs/progress.md: a location another
// thread changed was changed by an operation that got somewhere (two
// threads that keep undoing each other's attempts are not lock-free, and
// pass); a chain of links that is tested for null, and searched for no more
// than a key, has an end; a weak compare-and-swap does not fail for ever. A
// verdict that rests on a chain's end says so (PathVerdict::chain).

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

#include <optional>
#include <string>

namespace mlir::wtc {

// The standard library's atomic operations, by the function called: a
// member of std::atomic, of its bases or of its implementation, or one of
// the free functions std::atomic_*. `object` is the operand holding the
// atomic object's address, `expected` that of a compare-and-swap's
// expected value.
struct AtomicCall {
    enum Kind { None, Load, Store, Rmw, Cas } kind = None;
    unsigned object = 0, expected = 1;
    explicit operator bool() const { return kind != None; }
};
AtomicCall atomicCall(cir::CallOp call);
// Whether f is a function of the standard library's atomics, of any kind.
bool isAtomicLibrary(cir::FuncOp f);

struct PathVerdict {
    // Every way round has a reason; else `at` is a step on one that has
    // none (the last atomic operation before it goes round, when there is
    // one).
    bool finite = false;
    // Some way round relies on what another thread did: lock-free, not
    // wait-free.
    bool byOthers = false;
    // Every way round is counted, by one variable against one constant:
    // at most this many times round from where it starts; the variable and
    // the bound, for whoever knows where it starts.
    Operation *counter = nullptr;  // the variable's cir.alloca
    int64_t bound = 0, step = 0;
    bool inclusive = false;
    // Finite only if a chain of links it goes along has an end.
    bool chain = false;
    // Not finite, for all that is known, though a way round goes along a
    // chain tested for null: it goes on for something other threads write,
    // and the chain may be a circle.
    bool searches = false;
    // Too much to follow: read as having no reason.
    bool gaveUp = false;
    Operation *at = nullptr;
};

class LoopPaths {
public:
    // The ways round a cir.for, cir.while or cir.do.
    PathVerdict ofLoop(Operation *loop);
    // The ways a function calls itself again, directly.
    PathVerdict ofRecursion(cir::FuncOp f);

    // What a function writes, with all it calls: kept from one question to
    // the next.
    enum Writes : unsigned { nothing = 0, memory = 1, atomics = 2 };
    unsigned writesOf(cir::FuncOp f);

    // Whether a local variable may be reached other than by its name: its
    // address is stored, made an integer, returned, or handed to a function
    // that keeps it.
    bool escapes(cir::AllocaOp slot);
    // Whether a function keeps the pointer it is handed as parameter i, in
    // memory or in what it returns.
    bool keeps(cir::FuncOp f, unsigned i);

    // Whether nothing in the module writes a field of a record but the
    // record's constructors and code that has just allocated the object: a
    // key. That a file not seen here does not either is assumed.
    bool setOnce(Type record, unsigned member, ModuleOp module);

private:
    void findWrites(ModuleOp module);
    bool haveWrites = false;
    llvm::DenseSet<std::pair<Type, unsigned>> writtenLater;  // fields
    llvm::SmallVector<Type, 4> overwritten;                  // whole objects
    bool goesOn(Value address, bool variable);
    llvm::DenseMap<Operation *, unsigned> writes;
    llvm::DenseMap<Operation *, bool> escaped;
    llvm::DenseMap<std::pair<Operation *, unsigned>, bool> kept;
};

} // namespace mlir::wtc
