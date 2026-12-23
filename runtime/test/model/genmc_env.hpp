// What the models of the runtime's own headers share (run.sh): the headers
// are included as they are, and this file stands in for the parts of the
// platform GenMC does not run. It is included before any of them.
//
//   allocation    operator new and delete over malloc and free, which GenMC
//                 checks: a read of freed memory is an error.
//   exceptions    GenMC has none; a push's catch blocks are left out.
//   stream gate   replaced through its include guard by one that never
//                 waits: it reads a clock.
//   pause         nothing.
//   hazard.hpp    a chunk of few records, a scan at every retire, and no
//                 pthread keys: each thread is given its own record by
//                 bind(), as acquire() would give threads alive at once.
#pragma once

#include <assert.h>
#include <genmc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace std {
using ::abort;
using ::fprintf;
using ::memset;
}  // namespace std

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstring>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#define WTC_RUNTIME_STREAM_GATE_HPP
namespace wtc::rt {
inline std::uint64_t ticks() { return 0; }
inline std::uint64_t ensure_ticks_per_ms() { return 1000000; }
inline std::uint64_t ticks_per_ms() { return 1000000; }
struct stream_gate {
    bool should_wait(std::uint64_t) { return false; }
    bool probing() const { return false; }
    void waited(bool) {}
    std::uint64_t streams() const { return 0; }
};
}  // namespace wtc::rt
#define __builtin_ia32_pause() ((void)0)

void* operator new(std::size_t n) { return malloc(n); }
void* operator new(std::size_t n, std::align_val_t a) {
    const std::size_t to = static_cast<std::size_t>(a);
    return aligned_alloc(to, (n + to - 1) / to * to);
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, std::size_t) noexcept { free(p); }
void operator delete(void* p, std::align_val_t) noexcept { free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { free(p); }

#define try if (true)
#define catch(...) else if (false)
#define throw

#ifdef WTC_MODEL_HAZARD
#define WTC_HAZARD_CHUNK 5
#define WTC_HAZARD_SCAN_AT 1
typedef unsigned pthread_key_t;
inline int pthread_key_create(pthread_key_t*, void (*)(void*)) { return 0; }
inline int pthread_setspecific(pthread_key_t, const void*) { return 0; }
inline int pthread_atfork(void (*)(void), void (*)(void), void (*)(void)) { return 0; }
extern "C" int __cxa_guard_acquire(long* g) { return *reinterpret_cast<char*>(g) == 0; }
extern "C" void __cxa_guard_release(long* g) { *reinterpret_cast<char*>(g) = 1; }
extern "C" void __cxa_guard_abort(long*) {}
#include "hazard.hpp"

// The calling thread's record, the i-th.
static void bind(unsigned i) { wtc::rt::hazard::t_record = &wtc::rt::hazard::g_chunks.load()->recs[i]; }
// Called by main before the threads start: n records in use, main's the
// first.
static void setup(unsigned n) {
    wtc::rt::hazard::prepare();
    auto* c = wtc::rt::hazard::g_chunks.load();
    for (unsigned i = 0; i < n; ++i) c->recs[i].active.store(true);
    c->used.store(n);
    bind(0);
}
#endif
