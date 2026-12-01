// The solver's contract, on random constraint systems (wtc-pointsto-check
// fuzz): each solved in two rounds, constraints added between them, and its
// solution checked against every constraint. Before the delta of a node
// merged away while being passed on reached that node's successors, 3 of
// these 3000 seeds violated a constraint (20 of seeds 3001 to 20000).
//
// RUN: wtc-pointsto-check fuzz 1 3000 | FileCheck %s
//
// CHECK: seeds 3000, with a violated constraint 0
