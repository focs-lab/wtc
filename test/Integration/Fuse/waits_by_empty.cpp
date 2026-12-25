// Nothing taken, the consumer asks empty() till there is something. One look
// more is excused, for it may have work of its own after that; the next one
// ends its round. Else each push would pay some 10 us, and this takes minutes.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 199999990000000

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 1024> q;
long s;
int main() {
    std::thread consumer([] {
        for (int n = 0; n < 20000000;) {
            int v;
            if (q.pop(v)) s += v, ++n;
            else while (q.empty()) __builtin_ia32_pause();
        }
    });
    for (int i = 0; i < 20000000; ++i)
        while (!q.push(i));
    consumer.join();
    printf("%ld\n", s);
}
