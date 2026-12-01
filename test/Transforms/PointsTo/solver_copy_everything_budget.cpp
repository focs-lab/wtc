// The work budget inside a copy too long to follow byte by byte
// (wtc-pointsto-check copy-everything-budget): one pair of 16 KiB, which
// takes each of the source's 2048 locations to each of the destination's,
// under a budget of 1000 steps, stops within one set's propagation past
// the budget and is counted spent. Before, that loop did not ask the
// budget: the solve ran to 4,194,307 steps and did not count it spent.
//
// RUN: wtc-pointsto-check copy-everything-budget | FileCheck %s
//
// CHECK: budget 1000, stopped 1: OK
