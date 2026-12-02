// The outside makes no object of a class only the program's files have code
// for in storage of no known layout either (docs/lifting.md, "The outside
// calls a virtual function only on an object of its class"): the outside
// holds a task of a template on a closure type and storage the module
// allocated with no type it knows (malloc, ::operator new), and run()'s
// object is the task, not that storage. Storage of no known layout is
// storage of bytes for this: a task the module builds there is still
// run()'s object (a construction recorded). Before, every such storage the
// outside held passed.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=RAW
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <cstdlib>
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
int main() {
    auto lam = [] { ga = &x; };
    Task *a = new LambdaTask<decltype(lam)>(lam);
    ext(a);
    void *raw = std::malloc(64);
    ext(raw);
    void *more = ::operator new(64);
    ext(more);
    void *place = ::operator new(64);
    Task *b = new (place) LambdaTask<decltype(lam)>(lam);
    ext(b);
    return 0;
}

// RAW-NOT: points-to: LambdaTask<{{.*}}>::run().this -> {{.*}}heap@main#1
// RAW-NOT: points-to: LambdaTask<{{.*}}>::run().this -> {{.*}}heap@main#2
// CHECK: points-to: LambdaTask<{{.*}}>::run().this -> {{.*}}heap@main#3
