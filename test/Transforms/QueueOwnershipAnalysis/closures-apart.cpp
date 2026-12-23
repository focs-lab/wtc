// Two threads whose closures capture different things, one of them a
// std::map. Each closure is kept in the thread's state, and the sets took
// every state for that of every thread, so that what one closure holds was
// in the other, and the queue's address in the map; what is read back from
// the map and printed could then be the address. A state is only its
// own thread's, and libstdc++'s functions of a tree change the links of its
// nodes and not the values. Nothing leaves the file, whoever else is linked.
//
// RUN: %clangxx -std=c++17 -I%shim -O1 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis=open-world=true -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-NOT: escapes
// CHECK: remark: wtc: queue q in any app: spsc (producers: 1, consumers: 1)

#include "queue.hpp"

#include <iostream>
#include <map>
#include <thread>

struct app {
    wtc::queue<int> q;
    std::map<int, long> seen;
    void run() {
        std::map<int, long> &counts = seen;
        std::thread a([this] { for (int i = 0; i < 9; ++i) q.push(i); });
        std::thread b([this, &counts] {
            int v;
            for (int n = 0; n < 9;)
                if (q.try_pop(v)) {
                    ++n;
                    counts[v] += 2;
                }
        });
        a.join();
        b.join();
        std::cout << counts[1] << "\n";
    }
};

int main() {
    app x;
    x.run();
}
