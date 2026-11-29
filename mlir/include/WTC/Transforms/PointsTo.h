#ifndef WTC_TRANSFORMS_POINTSTO_H
#define WTC_TRANSFORMS_POINTSTO_H

// The points-to sets of a CIR module, by the inclusion-based solver of
// PointsToSolver.h. Nothing decides by them yet: `wtc-opt --wtc-points-to`
// prints them, for the tests.
//
// What the module's operations do with addresses becomes constraints:
//
//   - an alloca, a global, a function and a call of an allocator (one
//     heap object per call site, of no known layout) are objects; a typed
//     object has one location per scalar field, an array's elements being
//     one, at the first element's offsets;
//   - a load and a store of a scalar move it between a value and a field;
//     of a record, they move the record's fields' contents together into,
//     or out of, the one value (record values have no fields of their own
//     here);
//   - a member step, a base or derived class step, and a vptr's slot are
//     steps by their byte offsets (a vtable is an array of slots, and so,
//     like any array here, one location); a stride of a typed pointer
//     stays at the location (the elements are one); a stride of a byte
//     pointer, an integer made a pointer, and a step into an incomplete
//     record collapse the object (it may be any byte of it);
//   - an integer made a pointer may be any byte of what the integer was
//     made from, and of any object whose address the module converts to an
//     integer anywhere (exposed, as C's provenance model has it): the
//     integer may hold a value the sets do not follow, parsed from text,
//     alone or mixed with a known address;
//   - cir.copy and memcpy copy byte by byte at the same offsets, from each
//     offset the source and the destination stand for (a pointer to an
//     element of unknown index may run on to the end of the object);
//   - an atomic update of a pointer in memory (fetch_add, fetch_and)
//     leaves it at any byte of its object;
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
