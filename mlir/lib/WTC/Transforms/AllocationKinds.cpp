// Prints, for the tests, the allocator each function the module declares or
// defines takes memory from and gives it back to: allocationKind and
// deallocationKind (Utils.h), by name.

#include "WTC/Transforms/Passes.h"
#include "WTC/Transforms/Utils.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

using namespace mlir;

namespace mlir::wtc {
namespace {

StringRef kindName(AllocKind k) {
    switch (k) {
    case AllocKind::None: return "none";
    case AllocKind::Malloc: return "malloc";
    case AllocKind::New: return "new";
    case AllocKind::NewArray: return "new[]";
    case AllocKind::NewAligned: return "aligned new";
    case AllocKind::NewArrayAligned: return "aligned new[]";
    case AllocKind::Rte: return "rte";
    case AllocKind::Other: return "other";
    }
    return "?";
}

class AllocationKindsPass : public PassWrapper<AllocationKindsPass, OperationPass<ModuleOp>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(AllocationKindsPass)
    StringRef getArgument() const final { return "wtc-allocation-kinds"; }
    StringRef getDescription() const final {
        return "Report the allocator each function takes memory from and gives it back to";
    }
    void runOnOperation() override {
        for (cir::FuncOp f : getOperation().getOps<cir::FuncOp>())
            emitRemark(f.getLoc()) << "wtc: " << f.getSymName() << " allocates "
                                   << kindName(allocationKind(f)) << ", frees "
                                   << kindName(deallocationKind(f));
    }
};

}  // namespace

void registerWTCAllocationKindsPass() { PassRegistration<AllocationKindsPass>(); }
}  // namespace mlir::wtc
