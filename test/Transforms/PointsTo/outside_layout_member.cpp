// A member of a program-only object handed on its own, inside a member of a
// class the outside can name (docs/lifting.md, "The outside reads a
// program-only object only through classes it can name"). ext() is handed
// the Node at the start of an Item, a member of ImplC; Node and Item are
// pointer-interconvertible, so code the pass does not see may read the Item
// through reinterpret_cast<Item *> (an intrusive list's container_of). The
// outside reads and writes the outermost subobject around the handed part
// whose class it can name, the Item, and so names bc, which Item::payload
// holds. ImplC's own member own stays unread. Reading only the Node's
// extent would miss bc.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// CHECK: points-to: the outside names {{.*}}@bc{{[,}]}}
struct BoxC {
    int n;
};
struct Node {
    Node *next;
};
struct Item {
    Node node;
    BoxC *payload;
};
struct PubBase {
    void *x;
};
extern "C" void extC(Node *);
extern "C" void extBase(PubBase *);
namespace {
struct ImplC : PubBase {
    long own = 0;
    Item item;
};
}  // namespace
BoxC bc;
ImplC ic;
int main() {
    ic.item.payload = &bc;
    extBase(&ic);
    extC(&ic.item.node);
    return 0;
}
