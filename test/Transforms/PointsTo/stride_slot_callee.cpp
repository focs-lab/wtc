// A local slot whose address goes to a function of the module's that only
// loads from it and stores into it (a `const char *&` parameter, as fmt's
// parse_nonnegative_int takes) holds what that function stores, followed
// there (docs/lifting.md, "A byte pointer handed in walks its object").
// Here the byte pointer came in as walk()'s parameter, and skip() stores
// into its slot only that pointer moved on, so its stride walks the object
// it points into, whose fields stay apart. Before, the slot's address
// handed to a call counted as a reinterpretation, and the stride collapsed
// the object. A slot handed to a function that keeps its address, or to
// one without a body, still counts as reinterpreted.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
struct S {
    int *a;
    int *b;
};
int x, y, u, v;
int n;
const char **kept;
void opaque(const char *&p);
static void skip(const char *&p) { ++p; }
static void keep(const char *&p) { kept = &p; }
static void skipThrough(const char *&p) { skip(p); }
__attribute__((noinline)) const char *walk(const char *begin) {
    skipThrough(begin);
    return begin + n;
}
__attribute__((noinline)) const char *walkKept(const char *begin) {
    keep(begin);
    return begin + n;
}
__attribute__((noinline)) const char *walkOpaque(const char *begin) {
    opaque(begin);
    return begin + n;
}
int main() {
    S s{&x, &y};
    walk(reinterpret_cast<const char *>(&s));
    S t{&u, &v};
    walkKept(reinterpret_cast<const char *>(&t));
    S w{&u, &v};
    walkOpaque(reinterpret_cast<const char *>(&w));
    return 0;
}

// CHECK-DAG: points-to: main.s -> {@x}
// CHECK-DAG: points-to: main.s+8 -> {@y}
// CHECK-DAG: points-to: main.t (collapsed) -> {@u, @v}
// CHECK-DAG: points-to: main.w (collapsed) -> {@u, @v, outside}
