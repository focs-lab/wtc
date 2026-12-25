// The careful form of a consumer that sleeps: nothing taken, look once more, and
// then block in a read till the producer writes, which it does after its push.
// On the producer's thread that write would never come.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 1999000

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <unistd.h>
Ring<int, 4096> q;
int main() {
    int bell[2];
    if (pipe(bell)) return 1;
    long s = 0;
    std::thread consumer([&] {
        for (int n = 0; n < 2000;) {
            int v;
            char c;
            if (q.pop(v)) s += v, ++n;
            else if (q.empty() && read(bell[0], &c, 1) != 1) break;
        }
    });
    for (int i = 0; i < 2000; ++i) {
        while (!q.push(i));
        if (write(bell[1], "", 1) != 1) return 1;
        if (i % 20 == 0) usleep(100);
    }
    consumer.join();
    printf("%ld\n", s);
}
