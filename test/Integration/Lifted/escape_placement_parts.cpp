// An object made by placement new in raw storage makes the objects it
// holds, whose constructors, trivial ones, do not run: the analysis let a
// pointer to the class through at the storage and stopped the one to its
// member there, so what the program kept in the member was lost, and the
// queue lifted while other code read it through the pointer. Storage of
// bytes from new, of pointers, from an arena, and a member in an array.
//
// RUN: %wtc_cc --lift -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --lift -O1 -DPOINTERS %s -o %t.p.exe 2>&1 | FileCheck %s
// RUN: %t.p.exe | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --lift -O1 -DARENA %s -o %t.a.exe 2>&1 | FileCheck %s
// RUN: %t.a.exe | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --lift -O1 -DARRAY %s -o %t.r.exe 2>&1 | FileCheck %s
// RUN: %t.r.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: locked queue q_ in Q not lifted: (a) main makes a value that may point to it a pointer to std::queue<int
// OUT: waiting 2, 1 2

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <new>
#include <queue>

class Q {
    std::queue<int> q_;
    std::mutex m_;

public:
    void push(int v) { std::lock_guard<std::mutex> l(m_); q_.push(v); }
    bool try_pop(int& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = q_.front();
        q_.pop();
        return true;
    }
};

struct Link { int id; void* to; };
#if defined(ARRAY)
struct Outer { int kind; Link link[3]; Link& at() { return link[2]; } };
#else
struct Outer { int kind; Link link; Link& at() { return link; } };
#endif

class Arena {
    char* base_;
    std::size_t used_ = 0;

public:
    explicit Arena(std::size_t n) : base_(static_cast<char*>(std::malloc(n))) {}
    ~Arena() { std::free(base_); }
    void* alloc(std::size_t n) { void* p = base_ + used_; used_ += (n + 15) & ~std::size_t(15); return p; }
};

int main() {
    Q q;
#if defined(POINTERS)
    alignas(16) void* raw[sizeof(Outer) / sizeof(void*)];
    Outer* o = new (raw) Outer;
#elif defined(ARENA)
    Arena arena(4096);
    Outer* o = new (arena.alloc(sizeof(Outer))) Outer;
#else
    char* raw = new char[sizeof(Outer)];
    Outer* o = new (raw) Outer;
#endif
    o->at().to = &q;
    q.push(1);
    q.push(2);
    // Q is of standard layout: a pointer to it is one to its first member.
    std::printf("waiting %zu", static_cast<std::queue<int>*>(o->at().to)->size());
    int a = 0, b = 0;
    q.try_pop(a);
    q.try_pop(b);
    std::printf(", %d %d\n", a, b);
#if !defined(POINTERS) && !defined(ARENA)
    delete[] raw;
#endif
}
