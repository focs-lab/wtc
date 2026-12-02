// RUN: wtc-opt %s --wtc-points-to -o /dev/null | FileCheck %s
//
// A read of a vtable whose address goes through a select (docs/lifting.md,
// "A vtable is read only by the C++ ABI"): the ClangIR of
//   const void *slot(P *o) { return &typeid(*o); }
// called by main as got = slot(&p), with the type_info's slot address
// passed through a cir.select before the load. Where an address comes from
// is not known past a select, a conditional's result or a block's
// argument, so the read is taken for one of the ABI's and still reads the
// vtable: got holds P's type_info.
// Before, only casts, strides and a load of the vptr were followed, the
// read was taken for the program's own and skipped, and got held
// nothing.
//
// CHECK: points-to: @got -> {{.*}}@_ZTI1P{{.*}}


!rec_P = !cir.struct<"P" {data !cir.vptr}>
!s32i = !cir.int<s, 32>
!s64i = !cir.int<s, 64>
!s8i = !cir.int<s, 8>
!u64i = !cir.int<u, 64>
!u8i = !cir.int<u, 8>
!void = !cir.void
#loc9 = loc("t/sel.cpp":5:4)
#loc14 = loc("t/sel.cpp":6:18)
#loc15 = loc("t/sel.cpp":6:21)
#loc35 = loc(fused[#loc14, #loc15])
!rec_anon_struct = !cir.struct<{data !cir.ptr<!u8i>, data !cir.ptr<!u8i>}>
!rec_std3A3Atype_info = !cir.struct<class "std::type_info" {data !cir.vptr, data !cir.ptr<!s8i>}>
!rec_anon_struct1 = !cir.struct<{data !cir.array<!cir.ptr<!u8i> x 4>}>
module @"/home/alexey/dev/esc-work/t/sel.cpp" attributes {cir.default_tls_model = #cir.tls_model<tls_dyn>, cir.global_ctors = [#cir.global_ctor<"_GLOBAL__sub_I_sel.cpp", 65535>], cir.int_type_width = 32 : i32, cir.lang = #cir.lang<cxx>, cir.module_asm = [], cir.record_layouts = {P = #cir.record_layout<arg_passing_kind = cannot_pass_in_regs, has_trivial_dtor = false, record_align = 8>, "std::type_info" = #cir.record_layout<arg_passing_kind = cannot_pass_in_regs, has_trivial_dtor = false, record_align = 8>}, cir.size_type_width = 64 : i32, cir.triple = "x86_64-unknown-linux-gnu", dlti.dl_spec = #dlti.dl_spec<!llvm.ptr<270> = dense<32> : vector<4xi64>, !llvm.ptr<271> = dense<32> : vector<4xi64>, !llvm.ptr<272> = dense<64> : vector<4xi64>, i64 = dense<64> : vector<2xi64>, i128 = dense<128> : vector<2xi64>, f80 = dense<128> : vector<2xi64>, !llvm.ptr = dense<64> : vector<4xi64>, i1 = dense<8> : vector<2xi64>, i8 = dense<8> : vector<2xi64>, i16 = dense<16> : vector<2xi64>, i32 = dense<32> : vector<2xi64>, f16 = dense<16> : vector<2xi64>, f64 = dense<64> : vector<2xi64>, f128 = dense<128> : vector<2xi64>, "dlti.endianness" = "little", "dlti.mangling_mode" = "e", "dlti.legal_int_widths" = array<i32: 8, 16, 32, 64>, "dlti.stack_alignment" = 128 : i64, !cir.ptr<!cir.void> = #cir.ptr_spec<size = 64, abi = 64, preferred = 64, index = 64>>} {
  cir.global "private" hidden external @__dso_handle : !u8i loc(#loc30)
  cir.func private @__cxa_atexit(!cir.ptr<!cir.func<(!cir.ptr<!void>)>>, !cir.ptr<!void>, !cir.ptr<!u8i>) -> !s32i loc(#loc30)
  cir.global "private" constant external dso_local @_ZTV1P = #cir.vtable<{#cir.const_array<[#cir.ptr<null> : !cir.ptr<!u8i>, #cir.global_view<@_ZTI1P> : !cir.ptr<!u8i>, #cir.global_view<@_ZN1PD1Ev> : !cir.ptr<!u8i>, #cir.global_view<@_ZN1PD0Ev> : !cir.ptr<!u8i>]> : !cir.array<!cir.ptr<!u8i> x 4>}> : !rec_anon_struct1 {alignment = 8 : i64} loc(#loc31)
  cir.global external dso_local @p = #cir.const_record<{#cir.global_view<@_ZTV1P, [0 : i32, 2 : i32]> : !cir.vptr}> : !rec_P {alignment = 8 : i64, ast = #cir.var.decl.ast} loc(#loc30)
  cir.func internal private @__cxx_global_var_init() {
    %0 = cir.get_global @p : !cir.ptr<!rec_P> loc(#loc30)
    %1 = cir.get_global @_ZN1PD1Ev : !cir.ptr<!cir.func<(!cir.ptr<!rec_P>)>> loc(#loc30)
    %2 = cir.cast bitcast %1 : !cir.ptr<!cir.func<(!cir.ptr<!rec_P>)>> -> !cir.ptr<!cir.func<(!cir.ptr<!void>)>> loc(#loc30)
    %3 = cir.cast bitcast %0 : !cir.ptr<!rec_P> -> !cir.ptr<!void> loc(#loc30)
    %4 = cir.get_global @__dso_handle : !cir.ptr<!u8i> loc(#loc30)
    %5 = cir.call @__cxa_atexit(%2, %3, %4) : (!cir.ptr<!cir.func<(!cir.ptr<!void>)>>, !cir.ptr<!void>, !cir.ptr<!u8i>) -> !s32i loc(#loc30)
    cir.return loc(#loc30)
  } loc(#loc30)
  cir.global external dso_local @got = #cir.ptr<null> : !cir.ptr<!void> {alignment = 8 : i64} loc(#loc32)
  cir.global "private" external @_ZTVN10__cxxabiv117__class_type_infoE : !cir.ptr<!cir.ptr<!u8i>> {alignment = 8 : i64} loc(#loc3)
  cir.global constant external @_ZTS1P = #cir.const_array<"1P" : !cir.array<!s8i x 2>, trailing_zeros> : !cir.array<!s8i x 3> {alignment = 1 : i64} loc(#loc3)
  cir.global constant external @_ZTI1P = #cir.typeinfo<{#cir.global_view<@_ZTVN10__cxxabiv117__class_type_infoE, [2 : i32]> : !cir.ptr<!u8i>, #cir.global_view<@_ZTS1P> : !cir.ptr<!u8i>}> : !rec_anon_struct {alignment = 8 : i64} loc(#loc3)
  cir.func no_inline dso_local @_ZN1PD2Ev(%arg0: !cir.ptr<!rec_P> {llvm.align = 8 : i64, llvm.dereferenceable = 8 : i64, llvm.nonnull, llvm.noundef} loc("t/sel.cpp":5:4)) func_info<#cir.cxx_dtor<!rec_P>> attributes {"cir.target-cpu" = "x86-64", "cir.target-features" = "+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87", "cir.tune-cpu" = "generic", nothrow} {
    %0 = cir.alloca "this" align(8) init : !cir.ptr<!cir.ptr<!rec_P>> loc(#loc9)
    cir.store %arg0, %0 : !cir.ptr<!rec_P>, !cir.ptr<!cir.ptr<!rec_P>> loc(#loc10)
    %1 = cir.load %0 : !cir.ptr<!cir.ptr<!rec_P>>, !cir.ptr<!rec_P> loc(#loc9)
    cir.return loc(#loc8)
  } loc(#loc33)
  cir.func private dso_local @_ZN1PD1Ev(!cir.ptr<!rec_P>) alias(@_ZN1PD2Ev) func_info<#cir.cxx_dtor<!rec_P>> loc(#loc33)
  cir.func no_inline dso_local @_ZN1PD0Ev(%arg0: !cir.ptr<!rec_P> {llvm.align = 8 : i64, llvm.dereferenceable = 8 : i64, llvm.nonnull, llvm.noundef} loc("t/sel.cpp":5:4)) func_info<#cir.cxx_dtor<!rec_P>> attributes {"cir.target-cpu" = "x86-64", "cir.target-features" = "+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87", "cir.tune-cpu" = "generic", nothrow} {
    %0 = cir.alloca "this" align(8) init : !cir.ptr<!cir.ptr<!rec_P>> loc(#loc9)
    cir.store %arg0, %0 : !cir.ptr<!rec_P>, !cir.ptr<!cir.ptr<!rec_P>> loc(#loc10)
    %1 = cir.load %0 : !cir.ptr<!cir.ptr<!rec_P>>, !cir.ptr<!rec_P> loc(#loc9)
    cir.cleanup.scope {
      cir.call @_ZN1PD1Ev(%1) nothrow : (!cir.ptr<!rec_P> {llvm.align = 8 : i64, llvm.dereferenceable = 8 : i64, llvm.nonnull, llvm.noundef}) -> () loc(#loc33)
      cir.yield loc(#loc11)
    } cleanup all {
      %2 = cir.cast bitcast %1 : !cir.ptr<!rec_P> -> !cir.ptr<!void> loc(#loc9)
      %3 = cir.const #cir.int<8> : !u64i loc(#loc33)
      cir.call @_ZdlPvm(%2, %3) nothrow {builtin} : (!cir.ptr<!void> {llvm.noundef}, !u64i {llvm.noundef}) -> () loc(#loc33)
      cir.yield loc(#loc11)
    } loc(#loc11)
    cir.return loc(#loc8)
  } loc(#loc33)
  cir.func private @_ZdlPvm(!cir.ptr<!void> {llvm.noundef}, !u64i {llvm.noundef}) attributes {"cir.target-cpu" = "x86-64", "cir.target-features" = "+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87", "cir.tune-cpu" = "generic", nobuiltin, nothrow} loc(#loc)
  cir.func no_inline dso_local @_Z4slotP1P(%arg0: !cir.ptr<!rec_P> {llvm.noundef} loc(fused[#loc14, #loc15])) -> (!cir.ptr<!void> {llvm.noundef}) attributes {"cir.target-cpu" = "x86-64", "cir.target-features" = "+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87", "cir.tune-cpu" = "generic"} {
    %0 = cir.alloca "o" align(8) init : !cir.ptr<!cir.ptr<!rec_P>> loc(#loc35)
    %1 = cir.alloca "__retval" align(8) : !cir.ptr<!cir.ptr<!void>> loc(#loc13)
    cir.store %arg0, %0 : !cir.ptr<!rec_P>, !cir.ptr<!cir.ptr<!rec_P>> loc(#loc16)
    %2 = cir.load deref align(8) %0 : !cir.ptr<!cir.ptr<!rec_P>>, !cir.ptr<!rec_P> loc(#loc17)
    %3 = cir.const #cir.ptr<null> : !cir.ptr<!rec_P> loc(#loc17)
    %4 = cir.cmp eq %2, %3 : !cir.ptr<!rec_P> loc(#loc17)
    cir.if %4 {
      cir.call @__cxa_bad_typeid() {noreturn} : () -> () loc(#loc36)
      cir.unreachable loc(#loc36)
    } loc(#loc36)
    %5 = cir.vtable.get_vptr %2 : !cir.ptr<!rec_P> -> !cir.ptr<!cir.vptr> loc(#loc31)
    %6 = cir.load align(8) %5 : !cir.ptr<!cir.vptr>, !cir.vptr loc(#loc31)
    %7 = cir.const #cir.int<-1> : !s64i loc(#loc31)
    %8 = cir.cast bitcast %6 : !cir.vptr -> !cir.ptr<!cir.ptr<!rec_std3A3Atype_info>> loc(#loc31)
    %9 = cir.ptr_stride %8, %7 : (!cir.ptr<!cir.ptr<!rec_std3A3Atype_info>>, !s64i) -> !cir.ptr<!cir.ptr<!rec_std3A3Atype_info>> loc(#loc31)
    %sel = cir.select if %4 then %9 else %9 : (!cir.bool, !cir.ptr<!cir.ptr<!rec_std3A3Atype_info>>, !cir.ptr<!cir.ptr<!rec_std3A3Atype_info>>) -> !cir.ptr<!cir.ptr<!rec_std3A3Atype_info>> loc(#loc31)
    %10 = cir.load align(8) %sel : !cir.ptr<!cir.ptr<!rec_std3A3Atype_info>>, !cir.ptr<!rec_std3A3Atype_info> loc(#loc31)
    %11 = cir.cast bitcast %10 : !cir.ptr<!rec_std3A3Atype_info> -> !cir.ptr<!void> loc(#loc37)
    cir.store %11, %1 : !cir.ptr<!void>, !cir.ptr<!cir.ptr<!void>> loc(#loc38)
    %12 = cir.load %1 : !cir.ptr<!cir.ptr<!void>>, !cir.ptr<!void> loc(#loc38)
    cir.return %12 : !cir.ptr<!void> loc(#loc38)
  } loc(#loc34)
  cir.func private dso_local @__cxa_bad_typeid() attributes {noreturn} loc(#loc)
  cir.func no_inline dso_local @main() -> (!s32i {llvm.noundef}) attributes {"cir.target-cpu" = "x86-64", "cir.target-features" = "+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87", "cir.tune-cpu" = "generic"} {
    %0 = cir.alloca "__retval" align(4) : !cir.ptr<!s32i> loc(#loc23)
    %1 = cir.const #cir.int<0> : !s32i loc(#loc24)
    cir.store %1, %0 : !s32i, !cir.ptr<!s32i> loc(#loc24)
    %2 = cir.get_global @p : !cir.ptr<!rec_P> loc(#loc30)
    %3 = cir.call @_Z4slotP1P(%2) : (!cir.ptr<!rec_P> {llvm.noundef}) -> (!cir.ptr<!void> {llvm.noundef}) loc(#loc40)
    %4 = cir.get_global @got : !cir.ptr<!cir.ptr<!void>> loc(#loc32)
    cir.store align(8) %3, %4 : !cir.ptr<!void>, !cir.ptr<!cir.ptr<!void>> loc(#loc41)
    %5 = cir.const #cir.int<0> : !s32i loc(#loc28)
    cir.store %5, %0 : !s32i, !cir.ptr<!s32i> loc(#loc42)
    %6 = cir.load %0 : !cir.ptr<!s32i>, !s32i loc(#loc42)
    cir.return %6 : !s32i loc(#loc42)
  } loc(#loc39)
  cir.func internal private @_GLOBAL__sub_I_sel.cpp() {
    cir.call @__cxx_global_var_init() : () -> () loc(#loc30)
    cir.return loc(#loc)
  } loc(#loc)
} loc(#loc)
#loc = loc("/home/alexey/dev/esc-work/t/sel.cpp":0:0)
#loc1 = loc("t/sel.cpp":7:1)
#loc2 = loc("t/sel.cpp":7:3)
#loc3 = loc("t/sel.cpp":2:1)
#loc4 = loc("t/sel.cpp":4:1)
#loc5 = loc("t/sel.cpp":8:1)
#loc6 = loc("t/sel.cpp":8:13)
#loc7 = loc("t/sel.cpp":5:1)
#loc8 = loc("t/sel.cpp":5:10)
#loc10 = loc("t/sel.cpp":5:9)
#loc11 = loc(unknown)
#loc12 = loc("t/sel.cpp":6:1)
#loc13 = loc("t/sel.cpp":6:46)
#loc16 = loc("t/sel.cpp":6:24)
#loc17 = loc("t/sel.cpp":6:42)
#loc18 = loc("t/sel.cpp":6:41)
#loc19 = loc("t/sel.cpp":6:33)
#loc20 = loc("t/sel.cpp":6:43)
#loc21 = loc("t/sel.cpp":6:26)
#loc22 = loc("t/sel.cpp":9:1)
#loc23 = loc("t/sel.cpp":12:1)
#loc24 = loc("t/sel.cpp":9:12)
#loc25 = loc("t/sel.cpp":10:11)
#loc26 = loc("t/sel.cpp":10:18)
#loc27 = loc("t/sel.cpp":10:5)
#loc28 = loc("t/sel.cpp":11:12)
#loc29 = loc("t/sel.cpp":11:5)
#loc30 = loc(fused[#loc1, #loc2])
#loc31 = loc(fused[#loc3, #loc4])
#loc32 = loc(fused[#loc5, #loc6])
#loc33 = loc(fused[#loc7, #loc8])
#loc34 = loc(fused[#loc12, #loc13])
#loc36 = loc(fused[#loc18, #loc17])
#loc37 = loc(fused[#loc19, #loc20])
#loc38 = loc(fused[#loc21, #loc20])
#loc39 = loc(fused[#loc22, #loc23])
#loc40 = loc(fused[#loc25, #loc26])
#loc41 = loc(fused[#loc27, #loc26])
#loc42 = loc(fused[#loc29, #loc28])
