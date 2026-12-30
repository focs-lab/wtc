add_mlir_library(MLIRWTCTransforms
  AllocationKinds.cpp
  Blocking.cpp
  ClosedWorld.cpp
  CriticalSections.cpp
  DelegateSections.cpp
  FusionReport.cpp
  LibraryModels.cpp
  LiftNames.cpp
  LiftCIRToWTC.cpp
  LiftCQueues.cpp
  LiftLockedQueues.cpp
  LiftWaits.cpp
  LiftedBounded.cpp
  LowerWTCToCIR.cpp
  PathFields.cpp
  PointsTo.cpp
  PointsToSolver.cpp
  LoopPaths.cpp
  OpReading.cpp
  ProgressPaths.cpp
  ProgressRequirements.cpp
  QueueOwnershipAnalysis.cpp
  ThreadInstances.cpp
  VirtualCalls.cpp
  WTCAlignByOwner.cpp
  WTCBatchPushes.cpp
  WTCBorrowAnalysis.cpp
  WTCCensus.cpp
  WTCCheckProgress.cpp
  WTCFalseSharingDiagnose.cpp
  WTCFuse.cpp
  WaitLoops.cpp
  WTCPathReport.cpp
  WTCSpecialize.cpp
  WorkEstimate.cpp
  Utils.cpp

  LINK_COMPONENTS
  Demangle

  LINK_LIBS PUBLIC
  MLIRWTC

  # Every source here uses CIR types and attributes. This used to work only
  # because the archive's undefined references happened to be satisfied when
  # wtc-opt linked MLIRCIR itself; a second consumer would not be so lucky.
  MLIRCIR
  MLIRCIRInterfaces
  # The delegation of critical sections flattens the functions it outlines
  # from (cir-flatten-cfg, cir-hoist-allocas).
  MLIRCIRTransforms

  MLIRIR
  MLIRPass
  MLIRSupport
  MLIRTransformUtils
)