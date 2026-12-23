// Sections that can tell which thread runs them by something other than a
// call the pass knows by name, each refused; and beside them sections that
// use the same operations and cannot tell, each delegated. The pass reads
// every operation by one list (OpReading.h): one that is not on it, or is
// on it as not read, refuses.
//
// REQUIRES: x86_64-cir
// RUN: %cir_x86_64_cxx -std=c++20 -O1 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-delegate-sections=mutex=m -o /dev/null 2>&1 | FileCheck %s

#include <algorithm>
#include <atomic>
#include <coroutine>
#include <cstdint>
#include <cstring>
#include <functional>
#include <immintrin.h>
#include <pthread.h>
#include <x86intrin.h>

pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
long total;
double mean;
void *where;
struct lock {
    lock() noexcept { pthread_mutex_lock(&m); }
    ~lock() { pthread_mutex_unlock(&m); }
};
#define SECTION(name, params, ...) \
    __attribute__((noinline)) void name params noexcept { pthread_mutex_lock(&m); __VA_ARGS__; pthread_mutex_unlock(&m); }

// ---- A coroutine goes on with code the pass does not find.
void step(std::coroutine_handle<> h) noexcept { h.resume(); }
// CHECK-DAG: delegated section resumes #1 on m not delegated: (e) runs cir.coro.intrinsic.resume (a coroutine's: the code it goes on with is not known here), which the pass does not read
SECTION(resumes, (std::coroutine_handle<> h), step(h))

// ---- The exception being handled is the thread's. One a function catches
// itself, and throws again in its handler, is its own.
struct failure { int code; };
void classify() noexcept {
    try { throw; } catch (const failure &f) { total += f.code; } catch (...) { ++total; }
}
// CHECK-DAG: delegated section current_exception #1 on m not delegated: (a) depends on the thread that runs it: it throws again the exception its thread is handling (through classify)
SECTION(current_exception, (), classify())
void own_exception_helper(int x) noexcept {
    try {
        try { if (x) throw failure{x}; } catch (const failure &) { throw; }
    } catch (const failure &f) { total += f.code; }
}
// CHECK-DAG: delegated section own_exception #1 on m delegated
SECTION(own_exception, (int x), own_exception_helper(x))

// ---- Jumps out of a function, and where it returns to.
void *jump_buffer[5];
__attribute__((noinline)) void bail() { __builtin_longjmp(jump_buffer, 1); }
// CHECK-DAG: delegated section jumps #1 on m not delegated: (e) runs cir.eh.longjmp (a jump out of its function, or a second return into it), which the pass does not read (through bail)
SECTION(jumps, (int x), if (x) bail())
// CHECK-DAG: delegated section return_address #1 on m not delegated: (a) depends on the thread that runs it: it reads the address its function returns to
SECTION(return_address, (), where = __builtin_return_address(0))

// ---- The thread's own segment.
__attribute__((noinline)) unsigned long self_by_segment() noexcept {
    return *reinterpret_cast<unsigned long __attribute__((address_space(257))) *>(0x10);
}
// CHECK-DAG: delegated section segment #1 on m not delegated: (a) depends on the thread that runs it: it reaches memory through a segment (an address space of the target's) (through self_by_segment)
SECTION(segment, (), total = self_by_segment())

// ---- Inline assembly with no instruction, or one that waits for nothing:
// what matters is what it hands out.
// CHECK-DAG: delegated section stack_register #1 on m not delegated: (a) depends on the thread that runs it: inline assembly reads the register {rsp}
SECTION(stack_register, (), { register long sp asm("rsp"); asm volatile("" : "=r"(sp)); total = sp; })
// CHECK-DAG: delegated section stale_register #1 on m not delegated: (a) depends on the thread that runs it: inline assembly hands out a register it does not write
SECTION(stale_register, (), { long r; asm volatile("" : "=r"(r)); total = r; })
// CHECK-DAG: delegated section hidden_value #1 on m delegated
SECTION(hidden_value, (long x), { asm volatile("" : "+r"(x)); asm volatile("" : : "r"(x) : "memory"); total += x; })
// CHECK-DAG: delegated section time_stamp #1 on m delegated
SECTION(time_stamp, (), { unsigned lo; unsigned hi; asm volatile("rdtsc" : "=a"(lo), "=d"(hi)); total = lo + __rdtsc(); })

// ---- How deep the stack is, measured from the client's frame: by a
// number, by a difference, by which of two addresses comes first, and by a
// function that is handed the address.
struct context { uintptr_t base; char *limit; long ok; };
__attribute__((noinline)) bool deep_by_number(context *c) noexcept {
    char here;
    const uintptr_t p = reinterpret_cast<uintptr_t>(&here);
    return (c->base > p ? c->base - p : p - c->base) > 256 * 1024;
}
__attribute__((noinline)) bool deep_by_order(context *c) noexcept { char here; return &here < c->limit; }
__attribute__((noinline)) bool deep_by_difference(context *c) noexcept { char here; return &here - c->limit < 4096; }
__attribute__((noinline)) uintptr_t number(const void *p) noexcept { return reinterpret_cast<uintptr_t>(p); }
__attribute__((noinline)) bool deep_by_call(context *c) noexcept { char here; return number(&here) < c->base; }
// CHECK-DAG: delegated section depth_by_number #1 on m not delegated: (a) depends on the thread that runs it: it measures where a local variable is on the stack (through deep_by_number)
SECTION(depth_by_number, (context *c), if (!deep_by_number(c)) c->ok++)
// CHECK-DAG: delegated section depth_by_order #1 on m not delegated: (a) depends on the thread that runs it: it measures where a local variable is on the stack (through deep_by_order)
SECTION(depth_by_order, (context *c), if (!deep_by_order(c)) c->ok++)
// CHECK-DAG: delegated section depth_by_difference #1 on m not delegated: (a) depends on the thread that runs it: it measures where a local variable is on the stack (through deep_by_difference)
SECTION(depth_by_difference, (context *c), if (!deep_by_difference(c)) c->ok++)
// CHECK-DAG: delegated section depth_by_call #1 on m not delegated: (a) depends on the thread that runs it: it measures where a local variable is on the stack (through deep_by_call)
SECTION(depth_by_call, (context *c), if (!deep_by_call(c)) c->ok++)

// Local variables whose addresses are only used: a buffer filled and
// compared, a sort in place, a pointer into it moved along and subtracted,
// a value swapped through references, a range tested for overlap.
__attribute__((noinline)) long local_buffer(const char *s) noexcept {
    char copy[32];
    std::memset(copy, 0, sizeof copy);
    std::memcpy(copy, s, 8);
    const char *p = copy;
    while (*p) ++p;
    return std::memcmp(copy, s, 8) + (p - copy);
}
// CHECK-DAG: delegated section uses_buffer #1 on m delegated
SECTION(uses_buffer, (const char *s), total += local_buffer(s))
__attribute__((noinline)) long local_sort(int a, int b, int c) noexcept {
    int v[3] = {a, b, c};
    if (v[1] < v[0]) std::swap(v[0], v[1]);
    if (v[2] < v[1]) std::swap(v[1], v[2]);
    return std::max(v[0], v[1]) + (std::less<const int *>()(v, v + 3) ? 1 : 0);
}
// CHECK-DAG: delegated section uses_references #1 on m delegated
SECTION(uses_references, (int a, int b), total += local_sort(a, b, 3))
// The address of an object that is not the stack's, as a number: a hash,
// an alignment.
__attribute__((noinline)) unsigned bucket(const void *p) noexcept { return (reinterpret_cast<uintptr_t>(p) >> 4) % 64; }
// CHECK-DAG: delegated section hashes_pointer #1 on m delegated
SECTION(hashes_pointer, (context *c), total += bucket(c))

// ---- Floating point, in a program that leaves its environment alone, and
// intrinsics that only compute.
// CHECK-DAG: delegated section averages #1 on m delegated
SECTION(averages, (double x), mean += (x - mean) / static_cast<double>(++total))
// CHECK-DAG: delegated section checksum #1 on m delegated
SECTION(checksum, (long x), total = static_cast<long>(__builtin_popcountl(x)) + _mm_cvtsi128_si32(_mm_sad_epu8(_mm_set1_epi64x(x), _mm_setzero_si128())))

int main() {}
