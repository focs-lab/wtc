// --check-queue with a file linked and --lift: the class named reaches the
// check of the threads, and not the lifting passes, whose options are read
// from the same place.
//
// RUN: %clangxx -std=c++17 -DOTHER -c %s -o %t.o
// RUN: %wtc_cc --lift -std=c++17 -O1 --check-queue "Ring:push:pop" %s %t.o -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
//
// CHECK: wtc: queue @{{.*}}ring: declared spsc (by its type), verified in this translation unit

int answer();
#if defined(OTHER)
int answer() { return 0; }
#else
#include <atomic>
#include <thread>

class Ring {
    std::atomic<unsigned> head_{0}, tail_{0};
    int buf_[64];

public:
    bool push(int v) {
        const unsigned h = head_.load(std::memory_order_relaxed);
        if ((h + 1) % 64 == tail_.load(std::memory_order_acquire)) return false;
        buf_[h] = v;
        head_.store((h + 1) % 64, std::memory_order_release);
        return true;
    }
    bool pop(int& v) {
        const unsigned t = tail_.load(std::memory_order_relaxed);
        if (t == head_.load(std::memory_order_acquire)) return false;
        v = buf_[t];
        tail_.store((t + 1) % 64, std::memory_order_release);
        return true;
    }
};

static Ring ring;

int main() {
    std::thread p([] { while (!ring.push(1)) {} });
    int v = 0;
    while (!ring.pop(v)) {}
    p.join();
    return answer() + v - 1;
}
#endif
