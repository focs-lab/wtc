// Loops in the consumer's work that end by a number which a function they
// call brings down, one that also counts in an atomic and pushes to a queue
// its producer empties: they wait for nobody. Nor does one that brings an
// atomic up to date.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500 50400 999

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
Ring<int, 1024> trades;
std::atomic<long> matched{0};
std::atomic<int> most{0};
struct Book {
    int rounds = 0;
    void match(int* left) {
        const int part = *left < 10 ? *left : 10;
        *left -= part;
        ++rounds;
        matched.fetch_add(part);
        if (!trades.push(part)) matched.fetch_add(0);
    }
    void take(int v) {
        int was = most.load();
        while (was < v && !most.compare_exchange_weak(was, v));
        int left = v;
        while (left > 0) match(&left);
    }
};
Book book;
void eat() {
    for (int n = 0; n < 1000;) {
        int v;
        if (q.pop(v)) book.take(v), ++n;
    }
}
int main() {
    std::thread a(eat);
    int seen = 0, t;
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        while (trades.pop(t)) ++seen;
    }
    a.join();
    printf("%ld %d %d\n", matched.load(), book.rounds, most.load());
}
