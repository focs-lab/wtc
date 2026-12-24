// A second queue of the class, for the replies: what is done to it is not a
// look at this one. It yields while they have no room, so a producer that
// emptied them later would only be slow (refused_reply_room.cpp).
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 999000

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q, replies;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        while (!replies.push(v * 2)) std::this_thread::yield();
    }
}
int main() {
    std::thread a(eat);
    long s = 0;
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        int r;
        while (!replies.pop(r));
        s += r;
    }
    a.join();
    printf("%ld\n", s);
}
