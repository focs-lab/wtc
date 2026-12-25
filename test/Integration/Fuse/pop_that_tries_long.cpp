// The pop itself tries for a millisecond or two before it says that there is
// nothing. Each push would pay for that, so the consumer soon stays on its own
// thread; else this takes minutes.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 1799970000

#include <atomic>
#include <cstdio>
#include <thread>
struct Ring {
    std::atomic<unsigned> head{0}, tail{0};
    int slot[64];
    bool push(int v) {
        const unsigned h = head.load();
        if (h - tail.load() == 64) return false;
        slot[h % 64] = v;
        head.store(h + 1);
        return true;
    }
    bool pop(int &v) {
        for (int tries = 0; tries < 100000; ++tries) {
            const unsigned t = tail.load();
            if (t != head.load()) {
                v = slot[t % 64];
                tail.store(t + 1);
                return true;
            }
            __builtin_ia32_pause();
        }
        return false;
    }
} q;
long s;
int main() {
    std::thread consumer([] {
        for (int n = 0, v; n < 60000;)
            if (q.pop(v)) s += v, ++n;
    });
    for (int i = 0; i < 60000; ++i)
        while (!q.push(i));
    consumer.join();
    printf("%ld\n", s);
}
