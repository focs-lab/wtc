// As many cores as the load needs: while the consumer has little to do it runs
// on its producer's thread; when it takes most of that thread's time it goes
// to its own; and when it is calm it comes back. The kernel is asked where it
// is. The second time shows that it was not for good.
//
// RUN: %wtc_cc --fuse q --fuse-elastic --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// OUT: with its producer, on its own, with its producer, on its own, with its producer, all in order

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <chrono>
#include <cstring>
#include <unistd.h>
struct Item {
    int n, work;  // microseconds
};
Ring<Item, 64> q;
struct Thread {
    char name[64] = {};
    Thread() {
        if (readlink("/proc/thread-self", name, sizeof name - 1) < 0) name[0] = '?';
    }
};
std::atomic<int> here{-1};
bool inOrder = true;
void spin(int us) {
    const auto till = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
    while (std::chrono::steady_clock::now() < till);
}
int main() {
    const Thread producer;
    std::thread consumer([&] {
        for (int n = 0;; ++n) {
            Item i;
            while (!q.pop(i));
            if (i.work < 0) break;
            inOrder &= i.n == n;
            spin(i.work);
            here = !strcmp(Thread().name, producer.name);
        }
    });
    int n = 0;
    for (int phase = 0; phase < 5; ++phase) {
        // Until it is seen where it should be, a few times running.
        const int want = phase % 2 == 0;
        for (int seen = 0; seen < 20; seen = here == want ? seen + 1 : 0) {
            while (!q.push({n, want ? 1 : 50})) std::this_thread::yield();
            ++n;
            spin(want ? 50 : 5);
        }
        printf("%s, ", want ? "with its producer" : "on its own");
    }
    while (!q.push({0, -1})) std::this_thread::yield();
    consumer.join();
    printf("%s\n", inOrder ? "all in order" : "out of order");
}
