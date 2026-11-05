// RUN: wtc-opt %s --wtc-allocation-kinds -o /dev/null 2>&1 | FileCheck %s
//
// The allocator a call takes memory from and gives it back to, by the
// callee's name (allocationKind and deallocationKind, Utils.h). Only the
// replaceable global operator new and delete count, by their exact
// mangled names: a placement form, a class's own operator, or a name that
// only starts like one is none.

module {
  // The C library's.
  // CHECK: wtc: malloc allocates malloc, frees none
  cir.func private @malloc()
  // CHECK: wtc: calloc allocates malloc, frees none
  cir.func private @calloc()
  // CHECK: wtc: aligned_alloc allocates malloc, frees none
  cir.func private @aligned_alloc()
  // CHECK: wtc: posix_memalign allocates malloc, frees none
  cir.func private @posix_memalign()
  // CHECK: wtc: free allocates none, frees malloc
  cir.func private @free()
  // realloc replaces an object: neither a fresh allocation nor only a
  // deallocation.
  // CHECK: wtc: realloc allocates none, frees none
  cir.func private @realloc()

  // The global operator new: scalar and array, size_t of 64 and 32 bits,
  // aligned, nothrow.
  // CHECK: wtc: _Znwm allocates new, frees none
  cir.func private @_Znwm()
  // CHECK: wtc: _Znwj allocates new, frees none
  cir.func private @_Znwj()
  // CHECK: wtc: _Znam allocates new[], frees none
  cir.func private @_Znam()
  // CHECK: wtc: _ZnwmSt11align_val_t allocates aligned new, frees none
  cir.func private @_ZnwmSt11align_val_t()
  // CHECK: wtc: _ZnamSt11align_val_t allocates aligned new[], frees none
  cir.func private @_ZnamSt11align_val_t()
  // CHECK: wtc: _ZnwmRKSt9nothrow_t allocates new, frees none
  cir.func private @_ZnwmRKSt9nothrow_t()
  // CHECK: wtc: _ZnwmSt11align_val_tRKSt9nothrow_t allocates aligned new, frees none
  cir.func private @_ZnwmSt11align_val_tRKSt9nothrow_t()

  // The global operator delete: plain, sized, aligned, sized and aligned,
  // nothrow, array.
  // CHECK: wtc: _ZdlPv allocates none, frees new
  cir.func private @_ZdlPv()
  // CHECK: wtc: _ZdlPvm allocates none, frees new
  cir.func private @_ZdlPvm()
  // CHECK: wtc: _ZdlPvSt11align_val_t allocates none, frees aligned new
  cir.func private @_ZdlPvSt11align_val_t()
  // CHECK: wtc: _ZdlPvmSt11align_val_t allocates none, frees aligned new
  cir.func private @_ZdlPvmSt11align_val_t()
  // CHECK: wtc: _ZdlPvRKSt9nothrow_t allocates none, frees new
  cir.func private @_ZdlPvRKSt9nothrow_t()
  // CHECK: wtc: _ZdaPv allocates none, frees new[]
  cir.func private @_ZdaPv()
  // CHECK: wtc: _ZdaPvmSt11align_val_t allocates none, frees aligned new[]
  cir.func private @_ZdaPvmSt11align_val_t()

  // Placement new and delete hand out and free nothing; nor do a class's
  // own operators, which are the program's code.
  // CHECK: wtc: _ZnwmPv allocates none, frees none
  cir.func private @_ZnwmPv()
  // CHECK: wtc: _ZdlPvS_ allocates none, frees none
  cir.func private @_ZdlPvS_()
  // CHECK: wtc: _ZN4PoolnwEm allocates none, frees none
  cir.func private @_ZN4PoolnwEm()
  // CHECK: wtc: _ZN4PooldlEPv allocates none, frees none
  cir.func private @_ZN4PooldlEPv()

  // DPDK's heap, and a DPDK constructor whose object goes back another way.
  // CHECK: wtc: rte_zmalloc allocates rte, frees none
  cir.func private @rte_zmalloc()
  // CHECK: wtc: rte_free allocates none, frees rte
  cir.func private @rte_free()
  // CHECK: wtc: rte_ring_create allocates other, frees none
  cir.func private @rte_ring_create()

  // The program's own function.
  // CHECK: wtc: release allocates none, frees none
  cir.func private @release()
}
