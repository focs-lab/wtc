// The first stage pushes with a lock held, and the third takes it: within the
// push, though the second takes none. A recursive one it would even get.
//
// RUN: not %wtc_cc --fuse @a,@b --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %wtc_cc --fuse @a --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.a.exe
// RUN: timeout 60 %t.a.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: cannot be fused: its producer holds a lock at the push, and its consumer may take one
// OUT: 100

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <mutex>
Ring<int, 16> a, b;
std::recursive_mutex m;
long from = 100, to = 0, seen;
int main() {
    std::thread second([] {
        int v;
        while (!a.pop(v));
        while (!b.push(v));
    });
    std::thread third([] {
        int v;
        while (!b.pop(v));
        std::lock_guard<std::recursive_mutex> l(m);
        seen = from + to;
    });
    {
        std::lock_guard<std::recursive_mutex> l(m);
        from -= 5;
        while (!a.push(5));
        to += 5;
    }
    second.join();
    third.join();
    printf("%ld\n", seen);
}
