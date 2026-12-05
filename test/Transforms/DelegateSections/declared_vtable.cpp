// A virtual call in a section is resolved by the module's vtables only
// when every class the object may be of has its vtable here. Base's
// destructor is defined in another translation unit, so its vtable is
// only declared: an object of Base's own vtable, or of a class derived
// elsewhere, may be the receiver, and the call stays unresolved even in a
// whole program, though One, defined here, holds a function that takes
// no lock. (The requirements of progress, which only follow what may be
// reached, take One::get as a target:
// test/Transforms/Specialize/requirement-virtual-declared.cpp.)
//
// RUN: %clangxx -std=c++17 -fno-exceptions -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-delegate-sections=mutex=T::mu_ -o /dev/null 2>&1 | FileCheck %s
//
// CHECK: remark: wtc: delegated section T::run #1 on T::mu_ not delegated: (e) makes a virtual call on Base the pass cannot resolve

#include <mutex>

struct Base {
    virtual long get() noexcept = 0;
    virtual ~Base();  // defined in another translation unit
};
struct One : Base {
    long get() noexcept override { return 1; }
};

struct T {
    std::mutex mu_;
    long n = 0;
    Base *b = nullptr;
    void run() noexcept {
        std::lock_guard<std::mutex> g(mu_);
        n += b->get();
    }
};

int main() {
    T t;
    One *one = new One;
    t.b = one;
    t.run();
    return 0;
}
