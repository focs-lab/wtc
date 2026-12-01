// The solver (wtc-pointsto-check, PointsToSolver.h): a node merged into
// another while its delta is being passed on, by a collapse one of its
// constraints makes, still passes the delta on to its own successors. The
// merged node takes what each side passed on for passed on, so before, the
// merged-away node's successors never got it; with the other side already
// holding the location (-both), main lost it too.
//
// RUN: wtc-pointsto-check merge-gone-midway | FileCheck %s
// RUN: wtc-pointsto-check merge-gone-midway-both | FileCheck %s
//
// CHECK: OK
