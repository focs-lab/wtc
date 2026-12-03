// An object of a class only the program's files have code for, handed to
// code the pass does not see as a pointer to a public base reached through
// a cast via void * (docs/lifting.md, "The outside reads a program-only
// object only through classes it can name"). The module has no base
// conversion for the pair, so its base conversions show no base the outside
// can name; the outside still reads and writes the class it is handed at
// the location it is handed, PubV's bytes, and so names bv, which PubV::b
// holds. Reading only the handed location would miss it.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// CHECK: points-to: the outside names {{.*}}@bv{{[,}]}}
struct BoxV {
    int n;
};
struct PubV {
    void *a;
    BoxV *b;
};
extern "C" void ext(PubV *);
namespace {
struct ImplV : PubV {
    long own;
};
}  // namespace
BoxV bv;
ImplV iv;
int main() {
    PubV *pv = static_cast<PubV *>(static_cast<void *>(&iv));
    pv->b = &bv;
    ext(pv);
    return 0;
}
