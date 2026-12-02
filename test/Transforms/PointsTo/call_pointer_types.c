// In C the type of a call through a function pointer does not limit the
// functions it reaches (docs/lifting.md, "A call reaches only a function
// of its type"): the rule holds in C++ only, as the type filters do; C
// calls through a pointer of a compatible type, and an unprototyped one.
//
// RUN: %clang -std=gnu89 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
int x;
int *gx;
void takesInt(int *p) { gx = p; }
void (*fp)() = (void (*)())takesInt;
int main(void) {
    fp(&x);
    return 0;
}

// CHECK-DAG: points-to: takesInt.p -> {@x}{{$}}
