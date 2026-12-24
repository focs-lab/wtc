// errno goes with a consumer that is taken away between a call that failed and
// the question, and the producer keeps its own.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 200 wrong 0 0

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cerrno>
#include <unistd.h>
Ring<int, 64> q;
std::atomic<int> bell{0};
int wrong, done;
struct Bell {
    int heard = 0;
    void look() { heard = bell.load(); }
};
void eat() {
    Bell b;
    for (int i = 0; i < 200; ++i) {
        int v;
        while (!q.pop(v));
        if (close(-1) != -1) ++wrong;
        while (b.heard <= i) b.look();
        wrong += errno != EBADF;
        errno = EDOM;
        ++done;
    }
}
int main() {
    int mine = 0;
    std::thread t(eat);
    for (int i = 0; i < 200; ++i) {
        errno = ERANGE;
        while (!q.push(i));
        ++bell;
        mine += errno != ERANGE;
    }
    t.join();
    printf("%d wrong %d %d\n", done, wrong, mine);
}
