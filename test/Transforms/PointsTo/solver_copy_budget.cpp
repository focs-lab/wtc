// The work budget inside one copy (wtc-pointsto-check copy-budget): a copy
// between two pointers that each point to 300 objects of 64 locations,
// under a budget of 1000 steps, stops within one set's propagation past
// the budget. Before, the budget was asked
// only between constraints, and this one copy ran to 46,170,600 steps.
//
// RUN: wtc-pointsto-check copy-budget | FileCheck %s
//
// CHECK: budget 1000, stopped 1: OK
