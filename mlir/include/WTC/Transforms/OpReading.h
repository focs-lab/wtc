#pragma once

// The CIR operations the passes understand: one list, for the progress
// check, the batching passes (through Blocking.h) and the delegation of
// critical sections.
//
// Each of those passes proves something of all the code a function runs,
// so an operation it has never heard of must refuse, not pass. They used
// to test for the operations known to be a problem and let every other one
// through: resuming a coroutine, a longjmp, a load through %fs, an
// intrinsic that waits, were all invisible to them. The list turns that
// round. An operation of ClangIR is on it with what it does; one that is
// not on it, or is on it as not read, refuses in every pass, and names
// itself in the refusal. A test holds the list to the operations the
// pinned ClangIR registers, so that one a later version adds is met there
// first (test/Transforms/Progress/op-list.mlir).
//
// Two questions are asked of an operation, itself: what it calls (a
// callee, a region) is walked by whoever asks.
//
//   mayBlock     may it wait for another thread, or do something nobody
//                here reads?
//   tellsThread  does what it computes depend on the thread that runs it?

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "llvm/ADT/StringRef.h"

#include <optional>
#include <string>

namespace mlir::wtc {

enum class OpReading : uint8_t {
    Value,     // computes a value from its operands, and nothing else
    Plain,     // moves control, or touches the memory it is handed
    Float,     // as Plain, in floating point: rounded as the thread's
               // floating-point environment says
    Atomic,    // as Plain, on one atomic object
    Contents,  // read by its contents, not its name: a call, inline
               // assembly, an intrinsic, a throw
    Thread,    // waits for nothing, but answers by the thread that runs it
    NotRead,   // known, and not read: `why` says what it is
    Unknown,   // not on the list
};

struct OpFacts {
    OpReading reading = OpReading::Unknown;
    llvm::StringRef why;  // Thread, NotRead: what it does
};

// The list, by an operation's name ("cir.load").
OpFacts readingOf(llvm::StringRef name);

// Why an operation, itself, may wait for another thread, or cannot be
// said not to; nothing when it does not. A call, a throw and inline
// assembly are not answered here (Blocking.h reads them); an intrinsic is.
std::optional<std::string> mayBlock(Operation *op);

// Why what an operation, itself, computes or does may differ from one
// thread to another; nothing when it does not. Calls are not answered
// here. A thread-local variable's address, a stack frame's, the CPU's
// number, a pointer into a segment (%fs), the exception being handled, a
// register inline assembly hands out without writing it, and floating
// point compiled to respect the thread's rounding mode (an `fenv`
// attribute: -frounding-math, FENV_ACCESS) all do.
std::optional<std::string> tellsThread(Operation *op);

// Whether an operation rounds, or raises a floating-point exception.
bool isFloatArithmetic(Operation *op);

} // namespace mlir::wtc
