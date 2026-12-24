/* The substitute is told the slot count and the number of producers as the
   caller passes them, where the original keeps them in the struct. A
   conversion on the way that changes a value refuses: a slot count kept in
   fewer bits (300 slots in an unsigned char are 44, and the lifted queue
   took 299 elements where the original waited after 43), and a number of
   producers the runtime's int does not hold (UINT_MAX and SIZE_MAX, a queue
   that never finishes, were -1, a queue finished from the start).

   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s  -o %t.int.cir
   RUN: wtc-opt %t.int.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=INT
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DSLOTS_T=size_t -o %t.size.cir
   RUN: wtc-opt %t.size.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=INT
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s '-DSLOTS_T=unsigned char' -o %t.char.cir
   RUN: wtc-opt %t.char.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=CHAR
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DSLOTS_T=short -o %t.short.cir
   RUN: wtc-opt %t.short.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=SHORT
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DWRITERS_ARG_T=unsigned -DWRITERS_T=unsigned -DDONE_T=unsigned -o %t.uarg.cir
   RUN: wtc-opt %t.uarg.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=WIDE
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DWRITERS_ARG_T=long -DWRITERS_T=long -DDONE_T=long -o %t.larg.cir
   RUN: wtc-opt %t.larg.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=WIDE
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s '-DWRITERS_T=unsigned char' -o %t.kept.cir
   RUN: wtc-opt %t.kept.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=KEPT
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DWRITERS_T=unsigned -DDONE_T=unsigned -o %t.sign.cir
   RUN: wtc-opt %t.sign.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=KEPT
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DDONE_T=short -o %t.done.cir
   RUN: wtc-opt %t.done.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=DONE
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DDONE_T=unsigned -o %t.udone.cir
   RUN: wtc-opt %t.udone.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=DONE
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s '-DWRITERS_ARG_T=unsigned short' -o %t.small.cir
   RUN: wtc-opt %t.small.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=INT

   INT: C queue struct chan lifts (
   CHAR: C queue struct chan not lifted: (e) chan_open converts its slot count, parameter 1, to 8 bits, which do not hold all of its values
   SHORT: C queue struct chan not lifted: (e) chan_open converts its slot count, parameter 1, to 16 bits, which do not hold all of its values
   WIDE: C queue struct chan not lifted: (d) chan_open takes the number of producers, parameter 2, in a type that holds more than the substitute's int
   KEPT: C queue struct chan not lifted: (d) chan_open converts the number of producers, parameter 2, to a type that does not hold all of its values
   DONE: C queue struct chan not lifted: (d) done, which counts the terminations, is compared with writers in a type that does not hold the values of both
*/
#include "chan.h"

struct chan c;
int item;

int main(void) {
  void *v;
  chan_open(&c, 4, 1);
  chan_send(&c, &item);
  chan_writer_done(&c);
  chan_recv(&c, &v);
  chan_close(&c);
  return 0;
}
