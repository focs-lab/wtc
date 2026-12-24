// The producer pushes in a function it is handed, which may be another.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <functional>
Ring<int, 64> q;
long s;
int seen;
void eat() {
    for (int n = 0; n < 1000;) {
        int v;
        if (q.pop(v)) s += v, ++n;
    }
}
struct Feed {
    std::function<void(int)> on;
    void run() {
        for (int i = 0; i < 1000; ++i) on(i);
    }
};
int main(int argc, char**) {
    std::thread a(eat);
    Feed f;
    if (argc > 100) f.on = [](int) { ++seen; };
    else
        f.on = [](int i) {
            while (!q.push(i));
        };
    f.run();
    a.join();
    printf("%ld\n", s);
}
