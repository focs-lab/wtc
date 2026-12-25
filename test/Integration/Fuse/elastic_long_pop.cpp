// The pop itself spins for some 0.3 ms before it says that there is nothing,
// so the runtime means to leave the consumer on its own thread. Where that was
// decided on both sides at once it stayed on its producer's for ever, once in
// a hundred runs.
//
// RUN: %wtc_cc --fuse q --fuse-elastic --check-queue Queue:push:pop -std=c++17 -O2 %s -o %t.exe
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// OUT: 51040 0

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
struct Queue {
    std::atomic<unsigned> head{0}, tail{0};
    long slot[1024];
    bool push(long v) {
        const unsigned h = head.load();
        if (h - tail.load() == 1024) return false;
        slot[h % 1024] = v;
        head.store(h + 1);
        return true;
    }
    bool pop(long &v) {
        for (int tries = 0; tries < 20000; ++tries) {
            const unsigned t = tail.load();
            if (t != head.load()) {
                v = slot[t % 1024];
                tail.store(t + 1);
                return true;
            }
            __builtin_ia32_pause();
        }
        return false;
    }
} q;
void work(int us) {
    const auto till = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
    while (std::chrono::steady_clock::now() < till);
}
int main() {
    long sum = 0;
    int bad = 0;
    std::thread consumer([&] {
        for (long v = 0, want = 0; want < 320;)
            if (q.pop(v)) {
                bad += v != want++;
                sum += v;
                work(1);
            }
    });
    long i = 0;
    for (int round = 0; round < 8; ++round) {
        for (int k = 0; k < 40; ++k) {
            while (!q.push(i));
            ++i;
            work(10);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    consumer.join();
    printf("%ld %d\n", sum, bad);
}
