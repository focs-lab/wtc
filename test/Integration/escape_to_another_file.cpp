// A queue whose address reaches another file of the program, which pushes
// to it from a thread of its own (Inputs/escape_to_another_file.cpp), on
// each of the ways a list of escapes once missed: in an object handed over
// as its base class (BASE), an element of a vector (VECTOR), a closure in a
// std::function (CLOSURE), the argument of a thread whose entry is a
// pointer the other file sets (ENTRY), a std:: template specialised for a
// type of the program and defined there (SPECIALISED), bytes copied by
// memcpy (MEMCPY), a thrown pointer (THROWN), the result of a function of
// this file (RETURNED); and by an element's copy constructor, which the
// queue it is pushed to runs (ELEMENT), a distance between two objects
// (DISTANCE), assembly at file scope that names the queue (ASSEMBLY), text
// printed to a file (PRINTED) or to a standard output that is one
// (REOPENED), or spelled by what its bits pick: digits out of a table
// (DIGITS), a bit set or not (BITS), or as the second of two pointers
// copied in one 128-bit register (REGISTER). Each was found specialised to a ring with
// one producer, which lost elements. The analysis asks the points-to sets
// instead, in which what is not modelled is the outside's. With nothing
// handed over (NONE), the same two files keep the specialisation, with the
// queue's address on the standard output, a check of its alignment, and
// assembly that names another symbol. A weak function compiled with -c may
// be replaced by the other file's (WEAK).
//
// RUN: %clangxx -std=c++17 -I%shim -O1 -DBASE -c %S/Inputs/escape_to_another_file.cpp -o %t.base.o
// RUN: %wtc_cc -O1 -DBASE %s %t.base.o -o %t.base.exe 2>&1 | FileCheck %s --check-prefixes=ESCAPES,TO-BASE
// RUN: %t.base.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DVECTOR -c %S/Inputs/escape_to_another_file.cpp -o %t.vector.o
// RUN: %wtc_cc -O1 -DVECTOR %s %t.vector.o -o %t.vector.exe 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %t.vector.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DCLOSURE -c %S/Inputs/escape_to_another_file.cpp -o %t.closure.o
// RUN: %wtc_cc -O1 -DCLOSURE %s %t.closure.o -o %t.closure.exe 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %t.closure.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DENTRY -c %S/Inputs/escape_to_another_file.cpp -o %t.entry.o
// RUN: %wtc_cc -O1 -DENTRY %s %t.entry.o -o %t.entry.exe 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %t.entry.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DSPECIALISED -c %S/Inputs/escape_to_another_file.cpp -o %t.specialised.o
// RUN: %wtc_cc -O1 -DSPECIALISED %s %t.specialised.o -o %t.specialised.exe 2>&1 | FileCheck %s --check-prefixes=ESCAPES,TO-HASH
// RUN: %t.specialised.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DMEMCPY -c %S/Inputs/escape_to_another_file.cpp -o %t.memcpy.o
// RUN: %wtc_cc -O1 -DMEMCPY %s %t.memcpy.o -o %t.memcpy.exe 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %t.memcpy.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DTHROWN -c %S/Inputs/escape_to_another_file.cpp -o %t.thrown.o
// RUN: %wtc_cc -O1 -DTHROWN %s %t.thrown.o -o %t.thrown.exe 2>&1 | FileCheck %s --check-prefixes=ESCAPES,TO-HANDLER
// RUN: %t.thrown.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DRETURNED -c %S/Inputs/escape_to_another_file.cpp -o %t.returned.o
// RUN: %wtc_cc -O1 -DRETURNED %s %t.returned.o -o %t.returned.exe 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %t.returned.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DELEMENT -c %S/Inputs/escape_to_another_file.cpp -o %t.element.o
// RUN: %wtc_cc -O1 -DELEMENT %s %t.element.o -o %t.element.exe 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %t.element.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DDISTANCE -c %S/Inputs/escape_to_another_file.cpp -o %t.distance.o
// RUN: %wtc_cc -O1 -DDISTANCE %s %t.distance.o -o %t.distance.exe 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %t.distance.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DASSEMBLY -c %S/Inputs/escape_to_another_file.cpp -o %t.assembly.o
// RUN: %wtc_cc -O1 -DASSEMBLY %s %t.assembly.o -o %t.assembly.exe 2>&1 | FileCheck %s --check-prefixes=ESCAPES,TO-ASSEMBLY
// RUN: %t.assembly.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DPRINTED -c %S/Inputs/escape_to_another_file.cpp -o %t.printed.o
// RUN: %wtc_cc -O1 -DPRINTED %s %t.printed.o -o %t.printed.exe 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %t.printed.exe %t.address
// RUN: %clangxx -std=c++17 -I%shim -O1 -DREOPENED -c %S/Inputs/escape_to_another_file.cpp -o %t.reopened.o
// RUN: %wtc_cc -O1 -DREOPENED %s %t.reopened.o -o %t.reopened.exe 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %t.reopened.exe %t.address2
// RUN: %clangxx -std=c++17 -I%shim -O1 -DDIGITS -c %S/Inputs/escape_to_another_file.cpp -o %t.digits.o
// RUN: %wtc_cc -O1 -DDIGITS %s %t.digits.o -o %t.digits.exe 2>&1 | FileCheck %s --check-prefixes=ESCAPES,TO-BITS
// RUN: %t.digits.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DBITS -c %S/Inputs/escape_to_another_file.cpp -o %t.bits.o
// RUN: %wtc_cc -O1 -DBITS %s %t.bits.o -o %t.bits.exe 2>&1 | FileCheck %s --check-prefixes=ESCAPES,TO-BITS
// RUN: %t.bits.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DREGISTER -c %S/Inputs/escape_to_another_file.cpp -o %t.register.o
// RUN: %wtc_cc -O1 -DREGISTER %s %t.register.o -o %t.register.exe 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %t.register.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DWEAK -c %S/Inputs/escape_to_another_file.cpp -o %t.weak.o
// RUN: %wtc_cc -O1 -DWEAK -c %s -o %t.weak.main.o 2>&1 | FileCheck %s --check-prefix=ESCAPES
// RUN: %clangxx %t.weak.main.o %t.weak.o -pthread -o %t.weak.exe && %t.weak.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DNONE -c %S/Inputs/escape_to_another_file.cpp -o %t.none.o
// RUN: %wtc_cc -O1 -DNONE %s %t.none.o -o %t.none.exe 2>&1 | FileCheck %s --check-prefix=KEPT
// RUN: %t.none.exe
//
// ESCAPES: remark: wtc: a queue escapes this translation unit (
// TO-BASE-SAME: hand_over() hands a value that may point to it to submit(node*), which has no body here
// TO-HASH-SAME: std::hash<key>::operator()(key const&) const, which has no body here
// TO-HANDLER-SAME: report() throws a value that may point to it
// TO-BITS-SAME: {{main|hand_over\(\)}} decides by the bits of a value that may point to it
// TO-ASSEMBLY-SAME: assembly names the global
// ESCAPES: remark: wtc: queue @_ZL1q: unknown
// KEPT-NOT: escapes this translation unit
// KEPT: remark: wtc: queue @_ZL1q: spsc (producers: 1, consumers: 1)

#include "queue.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <emmintrin.h>
#include <functional>
#include <pthread.h>
#include <vector>

using ints = wtc::queue<int>;
constexpr int kEach = 100000;

static ints q;
void finish();   // joins the other file's thread

#if defined(BASE)
struct node { node *next = nullptr; };
struct job : node { ints *q; };
void submit(node *);
static job one;
static void hand_over() { one.q = &q; submit(&one); }
#elif defined(VECTOR)
void start(const std::vector<void *> &);
static void hand_over() { start(std::vector<void *>{&q}); }
#elif defined(CLOSURE)
void start(std::function<ints *()>);
static void hand_over() { start([p = &q] { return p; }); }
#elif defined(ENTRY)
extern void *(*entry)(void *);
static void hand_over() {
    pthread_t t;
    pthread_create(&t, nullptr, entry, &q);
    pthread_detach(t);
}
#elif defined(SPECIALISED)
struct key { ints *q; };
template <> struct std::hash<key> { std::size_t operator()(const key &) const; };
static void hand_over() { std::hash<key>()(key{&q}); }
#elif defined(MEMCPY)
void start(const char *);
static void hand_over() {
    char bytes[sizeof(ints *)];
    ints *p = &q;
    std::memcpy(bytes, &p, sizeof p);
    start(bytes);
}
#elif defined(THROWN)
void run(void (*)());
static void report() { throw static_cast<void *>(&q); }
static void hand_over() { run(report); }
#elif defined(RETURNED)
void start(void *);
static void *as_handle(ints *p) { return p; }
static void hand_over() { start(as_handle(&q)); }
#elif defined(ELEMENT)
void start(void *);
struct item {
    void *p = nullptr;
    item() = default;
    explicit item(void *x) : p(x) {}
    item(const item &o) : p(o.p) { if (p) start(p); }
    item &operator=(const item &) = default;
};
static wtc::queue<item> items;
static void hand_over() { item i(&q); items.push(i); }
#elif defined(DISTANCE)
void start(const char *, long);
static char anchor;
static void hand_over() { start(&anchor, reinterpret_cast<const char *>(&q) - &anchor); }
#elif defined(ASSEMBLY)
__asm__(".data\n.globl boxed_queue\n.align 8\nboxed_queue: .quad _ZL1q\n.text");
void start();
static void hand_over() { start(); }
#elif defined(PRINTED)
void start(const char *);
static const char *path;
static void hand_over() {
    std::FILE *f = std::fopen(path, "w");
    std::fprintf(f, "%p", static_cast<void *>(&q));
    std::fclose(f);
    start(path);
}
#elif defined(REOPENED)
void start(const char *);
static const char *path;
static void hand_over() {
    if (!std::freopen(path, "w", stdout)) return;
    std::printf("%p", static_cast<void *>(&q));
    std::fflush(stdout);
    start(path);
}
#elif defined(DIGITS)
void start(const char *);
static void hand_over() {
    auto bits = reinterpret_cast<std::uintptr_t>(&q);
    char text[17] = {};
    for (int i = 15; i >= 0; --i, bits >>= 4) text[i] = "0123456789abcdef"[bits & 15];
    start(text);
}
#elif defined(BITS)
void start(const bool *);
static void hand_over() {
    auto bits = reinterpret_cast<std::uintptr_t>(&q);
    bool set[64] = {};
    for (int i = 0; i < 64; ++i)
        if (bits >> i & 1) set[i] = true;
    start(set);
}
#elif defined(REGISTER)
void start(void *);
struct two { void *a, *b; };
static void hand_over() {
    two from{nullptr, &q}, to;
    _mm_storeu_si128(reinterpret_cast<__m128i *>(&to), _mm_loadu_si128(reinterpret_cast<__m128i *>(&from)));
    start(to.b);
}
#elif defined(WEAK)
__attribute__((weak)) void start(void *) {}
static void hand_over() { start(&q); }
#else
void start(void *);
static void hand_over() {
    std::printf("%p\n", static_cast<void *>(&q));
    if (reinterpret_cast<std::uintptr_t>(&q) % alignof(ints)) return;
    __asm__ volatile("# not_ZL1q");
    start(nullptr);
}
#endif

int main(int argc, char **argv) {
#if defined(PRINTED) || defined(REOPENED)
    path = argv[argc - 1];
#endif
    hand_over();
    for (int i = 0; i < kEach; ++i) q.push(1);
    finish();
    long sum = 0;
    int v;
    while (q.try_pop(v)) sum += v;
#if defined(NONE)
    return sum == kEach ? 0 : 1;
#else
    return sum == 2L * kEach ? 0 : 1;
#endif
}
