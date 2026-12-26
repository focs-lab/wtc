// A lock where the consumer may not be taken to its own thread to wait for it:
// the program is linked with code that is not read here, or it is an element
// of a wtc::queue that takes it, within the queue's own code.
//
// RUN: %wtc_cc --fuse @q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
// RUN: not %wtc_cc --fuse @q --check-queue Ring:push:pop -std=c++17 -O2 %s -Wl,-z,now -o %t.exe 2>&1 | FileCheck %s --check-prefix=LINKED
// RUN: not %wtc_cc --fuse @q --check-queue Ring:push:pop -std=c++17 -O2 -DBY_MEMBER %s -Wl,-z,now -o %t.exe 2>&1 | FileCheck %s --check-prefix=LINKED
// RUN: not %wtc_cc --fuse @own -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=ELEMENT
//
// OUT: 499500 1000
// LINKED: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer may take a lock, and the program has code that is not read here
// ELEMENT: error: wtc: fuse: the consumer of queue @own cannot be fused: an element's own code may take a lock

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include "queue.hpp"
#include <vector>
std::mutex m;
std::vector<int *> pool;
struct Buffer {  // goes back to its pool
    int *p = nullptr;
    Buffer() = default;
    explicit Buffer(int *p) : p(p) {}
    Buffer(Buffer &&o) noexcept : p(o.p) { o.p = nullptr; }
    Buffer &operator=(Buffer &&o) noexcept {
        std::swap(p, o.p);
        o.back();
        return *this;
    }
    ~Buffer() { back(); }
    void back() {
        if (!p) return;
        std::lock_guard<std::mutex> l(m);
        pool.push_back(p);
        p = nullptr;
    }
};
Ring<int, 64> q;
wtc::queue<Buffer> own;
long s, n;
struct Book {
    void add(int v) {
        std::lock_guard<std::mutex> l(m);
        s += v;
    }
} book;
void (Book::*volatile add)(int) = &Book::add;
int main() {
    std::thread a([] {
        for (int i = 0; i < 1000; ++i) {
            int v;
            while (!q.pop(v));
#ifdef BY_MEMBER
            (book.*add)(v);
#else
            book.add(v);
#endif
        }
    });
    std::thread b([] {
        Buffer x;
        while (n < 1000)
            if (own.try_pop(x)) ++n;
    });
    static int cells[1000];
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        own.push(Buffer(&cells[i]));
    }
    a.join();
    b.join();
    printf("%ld %ld\n", s, n);
}
