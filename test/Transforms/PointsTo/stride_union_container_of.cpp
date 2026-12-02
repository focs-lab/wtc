// container_of from a member that is a union of bytes (std::aligned_storage,
// as small-buffer and intrusive containers use; docs/lifting.md, "The
// layout rules"). The union is laid out as storage of bytes, but a pointer
// to it made a byte pointer is not an element of its array: a move from it
// may reach any byte of the object, here n.next, and the store through the
// recovered Node is there. Were a move inside the union kept in its cells,
// the recovered Node would be only the storage, and the store would miss
// n.next.
//
// RUN: %clangxx -std=c++20 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// CHECK: points-to: @sink -> {{.*}}@z
#include <cstddef>
#include <type_traits>
struct Node {
    void *next;
    std::aligned_storage_t<16, 8> storage;
};
Node n;
int z;
void *sink;
__attribute__((noinline)) Node *owner(void *st, long k) {
    return reinterpret_cast<Node *>(reinterpret_cast<char *>(st) - k);
}
int main(int argc, char **) {
    owner(&n.storage, argc > 0 ? 8 : 8)->next = &z;
    sink = n.next;
    return 0;
}
