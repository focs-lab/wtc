// The other tests ask what the program prints, which is the same where nothing
// was fused. This one asks the kernel on whose thread the consumer took its
// elements.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=FUSED
// RUN: %wtc_cc --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.plain.exe
// RUN: timeout 60 %t.plain.exe | FileCheck %s --check-prefix=PLAIN
//
// FUSED: 1999000 most on the producer's thread
// PLAIN: 1999000 none on the producer's thread

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cstring>
#include <unistd.h>
Ring<int, 64> q;
struct Thread {
    char name[64] = {};
    Thread() {
        if (readlink("/proc/thread-self", name, sizeof name - 1) < 0) name[0] = '?';
    }
};
int main() {
    const Thread producer;
    long s = 0;
    int here = 0;
    std::thread consumer([&] {
        for (int i = 0; i < 2000; ++i) {
            int v;
            while (!q.pop(v));
            s += v;
            here += !strcmp(Thread().name, producer.name);
        }
    });
    for (int i = 0; i < 2000; ++i)
        while (!q.push(i));
    consumer.join();
    printf("%ld %s on the producer's thread\n", s, here > 1000 ? "most" : here ? "some" : "none");
}
