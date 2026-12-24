/* (c) The mutex guards where a pop puts the element: the destination is
   the calling thread's own, a local no other thread has the address of
   when the pop runs. A global refuses, and so does a local of main's that
   a thread is started with, here in a struct on main's stack; a local of
   the thread's, read through a pointer to it, lifts. (d) A program that
   cancels threads keeps the original's waits, which are cancellation
   points.

   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s  -o %t.own.cir
   RUN: wtc-opt %t.own.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=OWN
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DGLOBAL -o %t.global.cir
   RUN: wtc-opt %t.global.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=SHARED
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DSTACK -o %t.stack.cir
   RUN: wtc-opt %t.stack.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=SHARED
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DBEFORE -o %t.batch.cir
   RUN: wtc-opt %t.batch.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=SHARED
   RUN: %clang -fclangir -emit-cir -I%S/Inputs %s -DCANCEL -o %t.cancel.cir
   RUN: wtc-opt %t.cancel.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=CANCEL

   OWN: C queue struct chan lifts (
   SHARED: C queue struct chan not lifted: (c) {{.*}} has an element put into {{.*}}, which another thread may reach ({{.*}}): the original wrote it with the mutex held
   CANCEL: C queue struct chan not lifted: (d) the program may cancel a thread (pthread_cancel), and the substitute's waits are no cancellation points
*/
#include "chan.h"

struct chan c;
int item;
void *last;
void **where;

struct job {
  struct chan *from;
  void *got;
};

static void *consumer(void *arg) {
  struct job *j = (struct job *)arg;
#if defined(GLOBAL)
  chan_recv(j->from, &last);
#elif defined(STACK)
  chan_recv(j->from, &j->got);
#elif defined(BEFORE)
  void *v = NULL;
  where = &v;
  chan_recv(j->from, &v);
#else
  void *v = NULL;
  void **p = &v;
  chan_recv(j->from, p);
  where = &v;
#endif
  return NULL;
}

int main(void) {
  pthread_t t;
  struct job j = {&c, NULL};
  chan_open(&c, 4, 1);
  pthread_create(&t, NULL, consumer, &j);
  chan_send(&c, &item);
  chan_writer_done(&c);
#if defined(CANCEL)
  pthread_cancel(t);
#endif
  pthread_join(t, NULL);
  chan_close(&c);
  return 0;
}
