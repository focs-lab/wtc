// Code the pass does not see reads an object of a class only the program's
// files have code for only through the classes it can name (docs/lifting.md,
// "The outside reads a program-only object only through classes it can
// name"). lib_start() is handed an Impl built on a lambda as a lib::Task,
// as std::thread is handed a _State_impl: it reads the Task base (the vptr)
// and calls run() virtually, which the analysis follows; the lambda's
// capture, a pointer to a, stays unnamed by the outside. lib_copy() is
// handed another Impl as raw memory with a size, as memcpy-like code may
// copy any object's bytes: it reads all of it, so b is named. lib_take() is
// handed a Pub, a class it can name: all of it, so c is named. Before, the
// outside read every member of the first Impl as well, and named a.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=HIDDEN
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=BYTES
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=PUBLIC
namespace lib {
struct Task {
    virtual ~Task();
    virtual void run() = 0;
};
}  // namespace lib
void lib_start(lib::Task *t);
void lib_copy(void *dst, const void *src, unsigned long n);
struct Pub {
    int *q;
};
void lib_take(Pub *p);
template <class F> struct Impl : lib::Task {
    F f;
    explicit Impl(F g) : f(g) {}
    void run() override { f(); }
};
int a, b, c;
int *ga, *gb;
int main() {
    int *pa = &a;
    auto l1 = [pa] { ga = pa; };
    lib_start(new Impl<decltype(l1)>(l1));
    int *pb = &b;
    auto l2 = [pb] { gb = pb; };
    auto *t2 = new Impl<decltype(l2)>(l2);
    char buf[64];
    lib_copy(buf, t2, sizeof *t2);
    Pub p{&c};
    lib_take(&p);
    return 0;
}

// The capture is read by run(), which the outside calls: ga holds a.
// HIDDEN: points-to: @ga -> {@a}{{$}}
// HIDDEN-NOT: the outside names {{.*}}@a{{[,}]}}
// HIDDEN: points-to: stats
// BYTES: points-to: the outside names {{.*}}@b{{[,}]}}
// PUBLIC: points-to: the outside names {{.*}}@c{{[,}]}}
