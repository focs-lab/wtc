// A third thread makes a function's static object, and waits for the producer
// in it; the consumer needs the same one.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 507

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <chrono>
Ring<int, 64> q;
std::atomic<bool> making{false}, pushed{false};
struct Table {
    int size;
    Table() {
        making = true;
        while (!pushed) std::this_thread::yield();
        size = 7;
    }
    ~Table() { size = 0; }
};
Table &table() {
    static Table t;
    return t;
}
long s;
int main() {
    std::thread consumer([] {
        for (int i = 0; i <= 200; ++i) {
            int v;
            while (!q.pop(v));
            if (v) s += v + table().size;
        }
    });
    for (int i = 0; i < 200; ++i) {  // by then it is on this thread
        while (!q.push(0));
        std::this_thread::sleep_for(std::chrono::microseconds(10));
    }
    std::thread maker([] { table(); });
    while (!making) std::this_thread::yield();
    while (!q.push(500));
    pushed = true;
    consumer.join();
    maker.join();
    printf("%ld\n", s);
}
