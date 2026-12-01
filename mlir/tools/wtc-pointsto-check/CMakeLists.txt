# The points-to solver's own checks (test/Transforms/PointsTo/solver_*):
# small constraint systems built by hand, and random ones whose solution is
# checked against every constraint. Built with the solver's source alone.
add_mlir_tool(wtc-pointsto-check
  wtc-pointsto-check.cpp
  ${PROJECT_SOURCE_DIR}/mlir/lib/WTC/Transforms/PointsToSolver.cpp
)

target_link_libraries(wtc-pointsto-check
  PRIVATE
  LLVMSupport
)
