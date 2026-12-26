// The consumer waits for its producer to end.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DUNTIL %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer joins a thread

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
long s;
int main() {
    std::thread producer([] {
        for (int i = 1; i <= 1000; ++i)
            while (!q.push(i));
        while (!q.push(0));
    });
    std::thread a([&] {
        for (;;) {
            int v;
            while (!q.pop(v));
            if (!v) break;
            s += v;
        }
#ifdef UNTIL
        timespec far{1 << 30, 0};
        pthread_timedjoin_np(producer.native_handle(), nullptr, &far);
#else
        producer.join();
#endif
    });
    a.join();
    printf("%ld\n", s);
}
