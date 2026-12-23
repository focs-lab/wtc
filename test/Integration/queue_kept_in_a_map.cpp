// The address of a queue as the key of a std::map, or of an unordered one
// (HASHED). libstdc++ keeps the code that balances the tree, and the one
// that sizes the table, in its library: both work on the nodes they are
// handed and keep nothing, so the queue stays in sight and is specialised.
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
// RUN: %wtc_cc -O1 -DHASHED %s -o %t.hashed.exe 2>&1 | FileCheck %s
// RUN: %t.hashed.exe
//
// CHECK-NOT: escapes
// CHECK: remark: wtc: queue @_ZL1q: spsc (producers: 1, consumers: 1)

#include "queue.hpp"

#include <map>
#include <unordered_map>

static wtc::queue<int> q;

int main() {
#if defined(HASHED)
    std::unordered_map<wtc::queue<int> *, int> names;
#else
    std::map<wtc::queue<int> *, int> names;
#endif
    names[&q] = 1;
    q.push(7);
    int v = 0;
    names.erase(&q);
    return q.try_pop(v) && v == 7 ? 0 : 1;
}
