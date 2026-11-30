/* A finding of the review of 30 Nov 2026, in C: the module reads the
   queue's first member as an int through offsetof arithmetic on a byte
   pointer, in a function reached through a pointer. The byte pointer
   collapses the holder late, after the queue's set had kept its location,
   so comparing locations could miss the read; it is compared by
   allocation. In C the pass's own check of conversions refuses the struct
   first, before the sets are asked: this test pins that the read is
   refused either way.

   RUN: %wtc_cc --lift -O0 -I%S/../../Transforms/LiftCQueues/Inputs %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
   RUN: %t.exe | FileCheck %s

   CHECK: put 1
   WHY: C queue struct chan not lifted: (a) peek converts a pointer to a struct that holds the queue to another type
*/
#include "chan.h"
#include <stddef.h>

struct holder {
  long tag;
  struct chan q;
};

static int peek(struct holder *h) {
  char *c = (char *)h;
  return *(int *)(c + offsetof(struct holder, q));
}
int (*volatile reader)(struct holder *) = peek;

int main(void) {
  struct holder h;
  h.tag = 0;
  chan_open(&h.q, 4, 1);
  int x = 7;
  chan_send(&h.q, &x);
  chan_writer_done(&h.q);
  printf("put %d\n", reader(&h));
  void *out;
  while (chan_recv(&h.q, &out) == 0) {
  }
  chan_close(&h.q);
  return 0;
}
