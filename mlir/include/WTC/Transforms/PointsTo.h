#ifndef WTC_TRANSFORMS_POINTSTO_H
#define WTC_TRANSFORMS_POINTSTO_H

// The points-to sets of a CIR module, by the inclusion-based solver of
// PointsToSolver.h. Nothing decides by them yet: `wtc-opt --wtc-points-to`
// prints them, for the tests.
//
// What the module's operations do with addresses becomes constraints:
//
//   - an alloca, a global, a function and a call of an allocator (one
//     heap object per call site) are objects; a typed object has one
//     location per scalar field. An array's elements are one, at the first
//     element's offsets, except in two kinds of array that keep them apart:
//     storage of bytes (up to 4096 bytes, cut into cells of a pointer's
//     size), in which the program may build objects whose members must
//     stay apart (std::function's buffer, an aligned buffer, an optional),
//     and a vtable's slots. A heap object is typed by the one pointer type
//     its result is cast to, as an array of that type; storage cast to
//     several types, or to none, has one location. A union's bytes are
//     one location, its members overlapping each in its own layout;
//   - a load and a store of a scalar move it between a value and a field.
//     A record value (a struct loaded, passed or returned whole) is the
//     address of a temporary of its own type, written where the value is
//     made: loading one copies the fields into it, storing one copies them
//     out, extracting a member reads that field, and copies of the value
//     alias the one temporary, which is never written again;
//   - a member step, a base or derived class step, and a vptr's slot are
//     steps by their byte offsets; a stride of a typed pointer stays at its
//     element where the elements are one. A stride in an array that keeps
//     its elements apart may reach any of them, and, when the array begins
//     where an enclosing subobject does, any field of the largest such
//     subobject (a pointer to its first byte may have been formed from
//     it). A stride of a byte pointer anywhere else, an integer made a
//     pointer, and a step into an incomplete record collapse the object (it
//     may be any byte of it); a step out of an object collapses it too, an
//     object being a whole allocation;
//   - an integer made a pointer may be any byte of what the integer was
//     made from, and of any object whose address the module converts to an
//     integer anywhere (exposed, as C's provenance model has it): the
//     integer may hold a value the sets do not follow, parsed from text,
//     alone or mixed with a known address;
//   - cir.copy and memcpy copy byte by byte at the same offsets, from each
//     offset the source and the destination stand for (a pointer to an
//     element of unknown index may run on to the end of the object);
//   - an atomic update of a pointer in memory (fetch_add, fetch_and)
//     moves it as a byte pointer's stride does;
//   - casts, block arguments, yields, returns and the other operations
//     pass what their operands hold to their results;
//   - a call of a function with a body links arguments to parameters and
//     the return to the result; a call through a pointer, each function the
//     pointer may hold; a call of a function with no body here, other than
//     an allocator, gives results that may be anything. What such a
//     function does with what it is handed is not modelled here: the code
//     the pass does not see is modelled by the escape analysis
//     (EscapeAnalysis.h), and these sets answer only for the module's own
//     flows.

#include "WTC/Transforms/PointsToSolver.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Value.h"

#include "llvm/Support/raw_ostream.h"

#include <memory>

namespace mlir::wtc {

class PointsTo {
public:
    PointsTo(ModuleOp module, pointsto::Options options = {});
    ~PointsTo();

    // The node of a value, or pointsto::kNone when the module never uses it.
    pointsto::Node nodeOf(Value v) const;
    pointsto::Solver &solver();

    // Every location of every alloca and global that holds something, and
    // what; then the solver's counts. For the tests.
    void print(llvm::raw_ostream &os);

private:
    class Builder;
    std::unique_ptr<Builder> builder;
};

}  // namespace mlir::wtc

#endif
