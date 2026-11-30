/* A pointer into an allocation reaches all of it (PointsTo.h): the library
   is handed a pointer to a member, and the callback it calls recovers the
   struct that holds it (container_of) and hands another member to the
   outside. So the whole struct is named.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stddef.h>
int obj;
struct handle { int fd; };
struct conn { int *data; struct handle h; };
void ext(int *);
void cb(struct handle *h) {
  struct conn *c = (struct conn *)((char *)h - offsetof(struct conn, h));
  ext(c->data);
}
void reg(struct handle *, void (*)(struct handle *));
struct conn g;
int main(void) {
  g.data = &obj;
  reg(&g.h, cb);
  return 0;
}

// CHECK-DAG: points-to: @g -> {@obj, outside}{{$}}
// CHECK: points-to: the outside names {&cb, @g, @g+8, @obj, outside}{{$}}
