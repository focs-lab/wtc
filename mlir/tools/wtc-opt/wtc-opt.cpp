#include "WTC/WTCDialect.h"
#include "WTC/Transforms/Passes.h"

#include "mlir/IR/DialectRegistry.h"
#include "mlir/InitAllDialects.h"
#include "mlir/InitAllPasses.h"
#include "mlir/Tools/mlir-opt/MlirOptMain.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"

int main(int argc, char **argv) {
  mlir::DialectRegistry registry;

  mlir::registerAllDialects(registry);
  mlir::registerAllPasses();

  registry.insert<mlir::wtc::WTCDialect>();
  registry.insert<cir::CIRDialect>();

  mlir::wtc::registerLiftCIRToWTCPass();
  mlir::wtc::registerLiftLockedQueuesPass();
  mlir::wtc::registerLiftCQueuesPass();
  mlir::wtc::registerLowerWTCToCIRPass();
  mlir::wtc::registerQueueOwnershipAnalysisPass();
  mlir::wtc::registerWTCSpecializePass();
  mlir::wtc::registerWTCBorrowAnalysisPass();
  mlir::wtc::registerWTCCheckProgressPass();
  mlir::wtc::registerWTCOpListPass();
  mlir::wtc::registerWTCBatchPushesPass();
  mlir::wtc::registerWTCBatchLocksPass();
  mlir::wtc::registerWTCFalseSharingDiagnosePass();
  mlir::wtc::registerWTCAlignByOwnerPass();
  mlir::wtc::registerWTCCensusPass();
  mlir::wtc::registerWTCCriticalSectionsPass();
  mlir::wtc::registerWTCDelegateSectionsPass();
  mlir::wtc::registerWTCPointsToPass();
  mlir::wtc::registerWTCPathReportPass();
  mlir::wtc::registerWTCFusePass();
  mlir::wtc::registerWTCAllocationKindsPass();

  return mlir::asMainReturnCode(
      mlir::MlirOptMain(argc, argv, "wtc-opt: the Well-tempered Compiler optimizer driver\n", registry));
}