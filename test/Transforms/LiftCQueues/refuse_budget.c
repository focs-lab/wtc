/* (f) The points-to analysis's work budget (the option work-budget): a
   struct that lifts with the default budget is refused when the budget is
   spent before the sets are complete, and the remark names the budget.

   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=DEFAULT
   RUN: wtc-opt %t.cir "--wtc-lift-c-queues=rewrite=false work-budget=5" -o /dev/null 2>&1 | FileCheck %s

   DEFAULT: C queue struct chan lifts
   CHECK: C queue struct chan not lifted: (a) a queue may be reached by code the pass does not see: the points-to analysis spent its work budget of 5 steps (the option work-budget) before its sets were complete, so code the pass does not see may name anything
   CHECK-NOT: lifts
*/
#include "chan.h"

struct chan q;

int main(void) {
  chan_open(&q, 4, 1);
  void *p;
  chan_send(&q, (void *)1);
  chan_writer_done(&q);
  while (chan_recv(&q, &p) == 0)
    ;
  chan_close(&q);
  return 0;
}
