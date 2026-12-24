// Exceptions being handled on both sides of the push: each side throws its own
// on.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 100 0 100 0

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <stdexcept>
Ring<int, 64> q;
int good, wrong;
int take() {
    int v;
    while (!q.pop(v));
    return v;
}
void eat() {
    for (int i = 0; i < 100; ++i) {
        try {
            try {
                throw std::runtime_error("consumer");
            } catch (...) {
                take();
                throw;
            }
        } catch (std::runtime_error&) {
            ++good;
        } catch (...) {
            ++wrong;
        }
    }
}
int main() {
    std::thread a(eat);
    int g = 0, w = 0;
    for (int i = 0; i < 100; ++i) {
        try {
            try {
                throw std::logic_error("producer");
            } catch (...) {
                while (!q.push(i));
                throw;
            }
        } catch (std::logic_error&) {
            ++g;
        } catch (...) {
            ++w;
        }
    }
    a.join();
    printf("%d %d %d %d\n", good, wrong, g, w);
}
