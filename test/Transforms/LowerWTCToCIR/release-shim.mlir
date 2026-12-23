// RUN: wtc-opt %s --lower-wtc-to-cir | FileCheck %s

// The shim's functions are annotated for the passes to find, and its batch
// operations are gnu::used, called or not. LLVM keeps what either names, so
// once the operations are lowered the shim's inline functions lose both,
// and those nothing calls can go. A function with one definition keeps
// what it has, and so does a function of the program's, whatever marks it.

!s32i = !cir.int<s, 32>
!void = !cir.void
!q = !cir.struct<"wtc::queue<int>" {data !s32i}>

module {
  cir.global "private" appending @llvm.compiler.used = #cir.const_array<[#cir.global_view<@batch_begin> : !cir.ptr<!void>, #cir.global_view<@mine> : !cir.ptr<!void>, #cir.global_view<@only_here> : !cir.ptr<!void>]> : !cir.array<!cir.ptr<!void> x 3> {section = "llvm.metadata"}
  cir.func linkonce_odr @push(%q: !cir.ptr<!q>, %v: !cir.ptr<!s32i>) [#cir.annotation<"wtc_queue_push">, #cir.annotation<"other">] {
    cir.return
  }
  cir.func linkonce_odr @batch_begin(%q: !cir.ptr<!q>, %b: !cir.ptr<!s32i>) [#cir.annotation<"wtc_queue_batch_begin">] {
    cir.return
  }
  cir.func linkonce_odr @mine() [#cir.annotation<"wtc_batch">] {
    cir.return
  }
  cir.func @only_here(%q: !cir.ptr<!q>, %v: !cir.ptr<!s32i>) [#cir.annotation<"wtc_queue_push">] {
    cir.return
  }
}

// CHECK: @llvm.compiler.used = #cir.const_array<[#cir.global_view<@mine> : !cir.ptr<!void>, #cir.global_view<@only_here> : !cir.ptr<!void>]> : !cir.array<!cir.ptr<!void> x 2>
// CHECK: @push({{.*}}) [#cir.annotation<"other">] {
// CHECK: @batch_begin(
// CHECK-NOT: annotation
// CHECK: @mine() [#cir.annotation<"wtc_batch">] {
// CHECK: @only_here({{.*}}) [#cir.annotation<"wtc_queue_push">] {
