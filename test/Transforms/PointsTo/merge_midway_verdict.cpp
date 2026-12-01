// A node merged away while the solver passes its delta on (points-to
// verdict): once late() has run, Buf's cursor points into Buf itself; the
// byte stride in step() collapses b while the solver is passing on the
// cycle contents(b.cur) -> tmp -> contents(b.cur), and that cycle's
// successor sink, handed to code the pass does not see, must still get b:
// the outside names b, and Buf is not confined.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir "--wtc-points-to=verdict=Buf" -o /dev/null | FileCheck %s
extern "C" void ext(void *);
struct Buf { long pad; char *cur; };
Buf b;
int other;
char *sink;
__attribute__((noinline)) void late(bool c) {
    if (c) b.cur = reinterpret_cast<char *>(&b.pad);
}
__attribute__((noinline)) void step(bool c, long *lp) {
    char *tmp = b.cur;
    if (c) tmp = reinterpret_cast<char *>(lp);
    b.cur = tmp--;
}
__attribute__((noinline)) void use() {
    sink = b.cur;
    ext(sink);
}
int main(int argc, char **) {
    b.cur = reinterpret_cast<char *>(&other);
    step(argc > 2, nullptr);
    late(argc > 1);
    use();
    return 0;
}

// CHECK: points-to: verdict Buf: 1 objects, 1 named by the outside: @b
