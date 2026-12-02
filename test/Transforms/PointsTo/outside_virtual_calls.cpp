// The outside calls a virtual function only on an object of its class
// (docs/lifting.md, "The outside calls a virtual function only on an object
// of its class"). Each task is handed to code the pass does not see, which
// may call its run() through the vtable it reaches:
//   LambdaTask<lambda>, a template instantiated on a closure type, and
//   Local, of an anonymous namespace and derived from the static class
//   Task: only the program's files have code for them, so run()'s object
//   is the task the outside holds, not what the outside makes;
//   Global, a class the outside could have code for: what the outside makes
//   still reaches run()'s object, as before.
// The type_info objects the outside holds are no task either: a type_info
// is std::type_info's or one of the C++ ABI's classes'.
// Before, LambdaTask's and Local's run() took only what the outside makes.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=MADE
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=TYPEINFO
extern "C" void ext(const void *);
int x, y, z;
int *ga, *gg, *gc;
struct Task {
    virtual ~Task() = default;
    virtual void run() = 0;
};
template <class F> struct LambdaTask : Task {
    F f;
    explicit LambdaTask(F g) : f(g) {}
    void run() override { f(); }
};
struct Global : Task {
    int *p = &y;
    void run() override { gg = p; }
};
namespace {
struct Local : Task {
    int *p = &z;
    void run() override { gc = p; }
};
}
int main() {
    auto lam = [] { ga = &x; };
    Task *a = new LambdaTask<decltype(lam)>(lam);
    ext(a);
    Task *g = new Global;
    ext(g);
    Task *c = new Local;
    ext(c);
    return 0;
}

// CHECK-DAG: points-to: LambdaTask<{{.*}}>::run().this -> {{.*}}heap@{{.*}}{{$}}
// CHECK-DAG: points-to: (anonymous namespace)::Local::run().this -> {{.*}}heap@{{.*}}{{$}}
// TYPEINFO-NOT: points-to: LambdaTask<{{.*}}>::run().this -> {{.*}}_ZTI
// TYPEINFO-NOT: points-to: (anonymous namespace)::Local::run().this -> {{.*}}_ZTI
// MADE-NOT: points-to: LambdaTask<{{.*}}>::run().this -> {{.*}}outside
// MADE-NOT: points-to: (anonymous namespace)::Local::run().this -> {{.*}}outside
// CHECK-DAG: points-to: Global::run().this -> {{.*}}outside{{.*}}{{$}}
