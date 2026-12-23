// What the check does not read is counted as blocking, each operation by
// its name (OpReading.h): the resumption of a coroutine, whose body may
// take any lock; a jump out of a function; an intrinsic that waits; an
// atomic access that is a call of libatomic. Intrinsics that only compute
// or hint are read, and with a double-width compare-and-swap so are the
// 16-byte accesses.
//
// REQUIRES: x86_64-cir
// RUN: %cir_x86_64_cxx -std=c++20 -I%shim -mwaitpkg -fclangir -emit-cir %s -o %t.cir
// RUN: not wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress -o /dev/null 2>&1 | FileCheck %s --check-prefixes=CHECK,NARROW
// RUN: %cir_x86_64_cxx -std=c++20 -I%shim -mwaitpkg -mcx16 -fclangir -emit-cir %s -o %t.wide.cir
// RUN: not wtc-opt %t.wide.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress -o /dev/null 2>&1 | FileCheck %s --check-prefixes=CHECK,WIDE

#include "progress.hpp"

#include <atomic>
#include <coroutine>
#include <cstdint>
#include <immintrin.h>
#include <x86intrin.h>

// CHECK-DAG: error: wtc: resume(std::__n4861::coroutine_handle<void>) is declared wait-free but can block
// CHECK-DAG: note: which runs cir.coro.intrinsic.resume (a coroutine's: the code it goes on with is not known here), so it is counted as blocking
WTC_WAIT_FREE void resume(std::coroutine_handle<> h) { h.resume(); }

void *where[5];
// CHECK-DAG: error: wtc: jump() is declared lock-free but can block
// CHECK-DAG: note: which runs cir.eh.longjmp (a jump out of its function, or a second return into it), so it is counted as blocking
WTC_LOCK_FREE void jump() { __builtin_longjmp(where, 1); }

// CHECK-DAG: error: wtc: wait_for_store(unsigned long) is declared lock-free but can block
// CHECK-DAG: note: which runs the intrinsic x86.umwait, which is not on the list of those read here, so it is counted as blocking
WTC_LOCK_FREE void wait_for_store(unsigned long until) { _umwait(0, until); }

struct alignas(16) Pair { uint64_t a, b; };
std::atomic<Pair> pair;
// NARROW-DAG: error: wtc: load_pair() is declared lock-free but can block
// NARROW-DAG: note: which accesses 16 bytes atomically, which without a double-width compare-and-swap (-mcx16) is a call of libatomic, which may take a lock
// WIDE-DAG: remark: wtc: load_pair() is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE uint64_t load_pair() { return pair.load(std::memory_order_acquire).a; }

// CHECK-DAG: remark: wtc: hints_and_bits(unsigned long) is declared wait-free: it is
WTC_WAIT_FREE uint64_t hints_and_bits(uint64_t x) {
    _mm_pause();
    const __m128i v = _mm_sad_epu8(_mm_set1_epi64x(static_cast<long long>(x)), _mm_setzero_si128());
    return __rdtsc() + static_cast<uint64_t>(_mm_cvtsi128_si64(v)) + static_cast<uint64_t>(__builtin_popcountll(x));
}

int main() {}
