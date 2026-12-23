// The list by which the passes read ClangIR's operations (OpReading.h) has
// every operation the pinned ClangIR registers: one a later version adds is
// met here, not in a program, where it would only refuse.
//
// RUN: wtc-opt %s --wtc-op-list -o /dev/null | FileCheck %s
//
// CHECK-DAG: value cir.add
// CHECK-DAG: plain cir.copy
// CHECK-DAG: floating point cir.fadd
// CHECK-DAG: atomic cir.atomic.cmpxchg
// CHECK-DAG: by its contents cir.call
// CHECK-DAG: tells the thread cir.frame_address
// CHECK-DAG: not read cir.coro.intrinsic.resume
// CHECK-DAG: not read cir.eh.longjmp
// CHECK: NOT ON THE LIST: 0

module {}
