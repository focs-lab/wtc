// The outside makes no object of a class only the program's files have code
// for, in storage of bytes neither (docs/lifting.md, "The outside calls a
// virtual function only on an object of its class"). The outside holds a
// task of a template on a closure type, and a collapsed record with a
// buffer of bytes large enough for one: run()'s object is the task, not the
// buffer. A task the module itself builds in a buffer of bytes it then
// hands to the outside (a placement new, a construction recorded) is still
// run()'s object. Before, every buffer of bytes the outside held that fits
// a task passed.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=JUNK
#include <new>
extern "C" void ext(const void *);
int x;
int *ga;
struct Task {
    virtual ~Task() = default;
    virtual void run() = 0;
};
template <class F> struct LambdaTask : Task {
    F f;
    explicit LambdaTask(F g) : f(g) {}
    void run() override { f(); }
};
struct Junk {
    long tag;
    char text[64];
};
Junk junk;
alignas(16) unsigned char place[64];
__attribute__((noinline)) char *bytesOf(long *t, int n) { return reinterpret_cast<char *>(t) + n; }
int main(int argc, char **) {
    auto lam = [] { ga = &x; };
    Task *a = new LambdaTask<decltype(lam)>(lam);
    ext(a);
    ext(bytesOf(&junk.tag, argc));
    Task *b = new (place) LambdaTask<decltype(lam)>(lam);
    ext(b);
    return 0;
}

// CHECK: points-to: LambdaTask<{{.*}}>::run().this -> {{.*}}@place{{.*}}{{$}}
// JUNK-NOT: points-to: LambdaTask<{{.*}}>::run().this -> {{.*}}@junk
