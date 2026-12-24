// The consumer waits for room in a second queue of the class, which its
// producer empties later, in a way that is not seen: coming to that queue is
// not coming back to its own.
//
// RUN: %wtc_cc --fuse @q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 5928800

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <optional>
Ring<int, 8> q, back;
void eat() {
    std::optional<int> pending;
    for (int i = 0; i < 400; ++i) {
        int v;
        while (!q.pop(v));
        for (int k = 0; k < 2; ++k) {
            pending = v + k;
            while (pending)
                if (back.push(*pending)) pending.reset();
        }
    }
}
int main() {
    std::thread a(eat);
    long s = 0;
    for (int round = 0; round < 50; ++round) {
        for (int i = 0; i < 8; ++i)
            while (!q.push(round * 8 + i));
        for (int i = 0; i < 16; ++i) {
            int v;
            while (!back.pop(v));
            s += v * 37 + 11;
        }
    }
    a.join();
    printf("%ld\n", s);
}
