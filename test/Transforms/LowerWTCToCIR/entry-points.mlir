// RUN: wtc-opt %s --lower-wtc-to-cir --reconcile-unrealized-casts | FileCheck %s

// A push or a try_pop on a queue that runs one known implementation calls
// the shim's entry point for it (wtc_impl_<implementation>_<operation>),
// the copying push the copying one and the moving push the moving one,
// which CIR types alike. Everything else keeps the call it was lifted
// from: the general-purpose queue, an operation that says nothing of its
// implementation, an implementation or a queue type without an entry
// point, and the waiting and bounded forms, which have none.

!s32i = !cir.int<s, 32>
!q = !cir.struct<"wtc::queue<int>" {data !s32i}>
!r = !cir.struct<"wtc::queue<long>" {data !s32i}>
!room = !cir.struct<"wtc::queue<int>::frame" {data !cir.array<!cir.int<u, 8> x 4>}>
!sp = !cir.struct<"std::shared_ptr<int>" {data !cir.ptr<!s32i>, data !cir.ptr<!s32i>}>

module {
  cir.func private @_ZN3wtc5queueIiE4pushERKi(!cir.ptr<!q>, !cir.ptr<!s32i>) [#cir.annotation<"wtc_queue_push">]
  cir.func private @_ZN3wtc5queueIiE4pushEOi(!cir.ptr<!q>, !cir.ptr<!s32i>) [#cir.annotation<"wtc_queue_push">]
  cir.func private @push_long(!cir.ptr<!r>, !cir.ptr<!s32i>) [#cir.annotation<"wtc_queue_push">]
  cir.func private @try_pop(!cir.ptr<!sp>, !cir.ptr<!q>) [#cir.annotation<"wtc_queue_try_pop">]
  cir.func private @try_pop_into(!cir.ptr<!q>, !cir.ptr<!s32i>) -> !cir.bool [#cir.annotation<"wtc_queue_try_pop_into">]
  cir.func private @pop_wait(!cir.ptr<!q>, !cir.ptr<!s32i>) -> !cir.bool [#cir.annotation<"wtc_queue_pop_wait">]

  // The moving overload first: the order must not matter.
  cir.func private @_ZN3wtc5queueIiE9push_ringEOi(!cir.ptr<!q>, !cir.ptr<!s32i>) [#cir.annotation<"wtc_impl_spsc_push">, #cir.annotation<"wtc_impl_spsc_inline_push">]
  cir.func private @_ZN3wtc5queueIiE9push_ringERKi(!cir.ptr<!q>, !cir.ptr<!s32i>) [#cir.annotation<"wtc_impl_spsc_push">, #cir.annotation<"wtc_impl_spsc_inline_push">]
  cir.func private @pop_ring_borrow(!cir.ptr<!sp>, !cir.ptr<!q>, !cir.ptr<!room> {llvm.align = 64 : i64}) [#cir.annotation<"wtc_impl_spsc_inline_try_pop">]
  cir.func private @pop_ring_into(!cir.ptr<!q>, !cir.ptr<!s32i>) -> !cir.bool [#cir.annotation<"wtc_impl_spsc_try_pop_into">, #cir.annotation<"wtc_impl_spsc_inline_try_pop_into">]

  // CHECK-LABEL: cir.func @chosen
  cir.func @chosen(%p: !cir.ptr<!q>, %v: !cir.ptr<!s32i>, %slot: !cir.ptr<!sp>) {
    %h = builtin.unrealized_conversion_cast %p : !cir.ptr<!q> to !wtc.queue<!q>
    // CHECK-NEXT: cir.call @_ZN3wtc5queueIiE9push_ringERKi(
    "wtc.queue_push"(%h, %v) {impl = #wtc.impl<spsc>, fallback_impl = @_ZN3wtc5queueIiE4pushERKi, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!s32i>) -> ()
    // CHECK-NEXT: cir.call @_ZN3wtc5queueIiE9push_ringEOi(
    "wtc.queue_push"(%h, %v) {impl = #wtc.impl<spsc_inline>, fallback_impl = @_ZN3wtc5queueIiE4pushEOi, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!s32i>) -> ()
    // CHECK-NEXT: cir.call @pop_ring_into(%arg0, %arg1)
    %a = "wtc.queue_pop"(%h, %v) {impl = #wtc.impl<spsc>, transfer, fallback_impl = @try_pop_into, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!s32i>) -> !cir.bool
    // CHECK-NEXT: cir.call @pop_ring_into(%arg0, %arg1)
    %b = "wtc.queue_pop"(%h, %v) {impl = #wtc.impl<spsc_inline>, transfer, fallback_impl = @try_pop_into, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!s32i>) -> !cir.bool
    // CHECK-NEXT: cir.return
    cir.return
  }

  // A pop that borrows also gets room for the element, as aligned as the
  // entry point's parameter says, in the scope of the shared_ptr's slot and
  // not of the pop. One whose slot is not in sight keeps its call, and so
  // does one that does not borrow.
  // CHECK-LABEL: cir.func @borrowed
  cir.func @borrowed(%p: !cir.ptr<!q>, %elsewhere: !cir.ptr<!sp>) {
    %h = builtin.unrealized_conversion_cast %p : !cir.ptr<!q> to !wtc.queue<!q>
    // CHECK-NEXT: %[[ROOM:.*]] = cir.alloca "wtc.element" align(64)
    // CHECK-NEXT: %[[SLOT:.*]] = cir.alloca "e" align(8)
    %slot = cir.alloca "e" align(8) : !cir.ptr<!sp>
    // CHECK-NEXT: cir.scope {
    cir.scope {
      // CHECK-NEXT: cir.call @pop_ring_borrow(%[[SLOT]], %arg0, %[[ROOM]])
      "wtc.queue_pop"(%h, %slot) {impl = #wtc.impl<spsc_inline>, borrowed, fallback_impl = @try_pop, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!sp>) -> ()
    }
    // CHECK: cir.call @try_pop(%arg1, %arg0) : (!cir.ptr<{{.*}}> {llvm.sret = {{.*}}}, !cir.ptr<{{.*}}>) -> ()
    "wtc.queue_pop"(%h, %elsewhere) {impl = #wtc.impl<spsc_inline>, borrowed, fallback_impl = @try_pop, source_queue_type = !cir.ptr<!q>, source_arg_attrs = [{llvm.sret = !sp}, {}]} : (!wtc.queue<!q>, !cir.ptr<!sp>) -> ()
    // CHECK-NEXT: cir.call @try_pop(%[[SLOT]], %arg0)
    "wtc.queue_pop"(%h, %slot) {impl = #wtc.impl<spsc_inline>, fallback_impl = @try_pop, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!sp>) -> ()
    // CHECK-NEXT: cir.return
    cir.return
  }

  // CHECK-LABEL: cir.func @kept
  cir.func @kept(%p: !cir.ptr<!q>, %pl: !cir.ptr<!r>, %v: !cir.ptr<!s32i>, %slot: !cir.ptr<!sp>) {
    %h = builtin.unrealized_conversion_cast %p : !cir.ptr<!q> to !wtc.queue<!q>
    %hl = builtin.unrealized_conversion_cast %pl : !cir.ptr<!r> to !wtc.queue<!r>
    // CHECK-NEXT: cir.call @_ZN3wtc5queueIiE4pushERKi(
    "wtc.queue_push"(%h, %v) {impl = #wtc.impl<generic>, fallback_impl = @_ZN3wtc5queueIiE4pushERKi, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!s32i>) -> ()
    // CHECK-NEXT: cir.call @_ZN3wtc5queueIiE4pushERKi(
    "wtc.queue_push"(%h, %v) {fallback_impl = @_ZN3wtc5queueIiE4pushERKi, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!s32i>) -> ()
    // CHECK-NEXT: cir.call @_ZN3wtc5queueIiE4pushERKi(
    "wtc.queue_push"(%h, %v) {impl = #wtc.impl<mpsc>, fallback_impl = @_ZN3wtc5queueIiE4pushERKi, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!s32i>) -> ()
    // CHECK-NEXT: cir.call @push_long(
    "wtc.queue_push"(%hl, %v) {impl = #wtc.impl<spsc>, fallback_impl = @push_long, source_queue_type = !cir.ptr<!r>} : (!wtc.queue<!r>, !cir.ptr<!s32i>) -> ()
    // CHECK-NEXT: cir.call @try_pop(%arg3, %arg0)
    "wtc.queue_pop"(%h, %slot) {impl = #wtc.impl<spsc>, fallback_impl = @try_pop, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!sp>) -> ()
    // CHECK-NEXT: cir.call @pop_wait(
    %a = "wtc.queue_pop"(%h, %v) {impl = #wtc.impl<spsc>, transfer, wait, fallback_impl = @pop_wait, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!s32i>) -> !cir.bool
    // CHECK-NEXT: cir.call @try_pop_into(
    %b = "wtc.queue_pop"(%h, %v) {impl = #wtc.impl<spsc>, transfer, bounded, fallback_impl = @try_pop_into, source_queue_type = !cir.ptr<!q>} : (!wtc.queue<!q>, !cir.ptr<!s32i>) -> !cir.bool
    // CHECK-NEXT: cir.return
    cir.return
  }
}
