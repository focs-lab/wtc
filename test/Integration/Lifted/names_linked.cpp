// A file linked with this one that has the class too, whose template
// argument the front end and the demangler spell apart: a number of type
// size_t, brought to one spelling, and an enumerator, which cannot be, so
// that any instance the file names counts. (Such a class never lifted
// before, its functions being taken for another's, so this was not reached.)
//
// RUN: %clangxx -std=c++17 -O1 -DOTHER -c %s -o %t.o
// RUN: %wtc_cc --lift -std=c++17 -O1 %s %t.o -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
// RUN: %clangxx -std=c++17 -O1 -DOTHER -DENUM -c %s -o %t.e.o
// RUN: %wtc_cc --lift -std=c++17 -O1 -DENUM %s %t.e.o -o %t.e.exe 2>&1 | FileCheck %s
// RUN: %t.e.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: locked queue q_ in Q<{{.*}} not lifted: {{.*}}(f) a file linked with this one names Q<
// OUT: 1 2 other 5

#include <cstddef>
#include <cstdio>
#include <mutex>
#include <queue>

#if defined(ENUM)
enum Color { Red, Green };
template <Color K>
#else
template <std::size_t K>
#endif
class Q {
    std::queue<int> q_;
    std::mutex m_;

public:
    __attribute__((noinline)) void push(int v) { std::lock_guard<std::mutex> l(m_); q_.push(v); }
    __attribute__((noinline)) bool try_pop(int& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = q_.front();
        q_.pop();
        return true;
    }
};

#if defined(ENUM)
using Queue = Q<Green>;
#else
using Queue = Q<16>;
#endif

int other();
#if defined(OTHER)
int other() {
    Queue mine;
    mine.push(5);
    int v = 0;
    mine.try_pop(v);
    return v;
}
#else
int main() {
    Queue q;
    q.push(1);
    q.push(2);
    int a = 0, b = 0;
    q.try_pop(a);
    q.try_pop(b);
    std::printf("%d %d other %d\n", a, b, other());
}
#endif
