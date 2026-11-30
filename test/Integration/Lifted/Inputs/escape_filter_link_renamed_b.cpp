// The other file of escape_filter_link_renamed.cpp: its own class B of an
// anonymous namespace, whose tail padding D reuses ("B.base"), hands the
// queue to their_peek through a member call on the D.
#include "other_unit.h"
extern "C" void their_peek(void *q);  // escape_peek_b.cpp: reads the queue as written
namespace {
struct B {
    LQ<int> *qp;
    void leak() { their_peek(qp); }
protected:
    char c;  // not an aggregate: not POD for layout, tail padding reused
};
struct D : B {
    char d;
};
}  // namespace
void use(LQ<int> *q) {
    D d;
    d.qp = q;
    d.leak();
}
