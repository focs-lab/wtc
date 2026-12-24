/* (c) A batch puts its elements into the cells the caller's ring points to,
   and those are the calling thread's own as well: a ring that is a local,
   over an array every thread can read, refuses. The ring alone was looked
   at. Over memory the thread allocated, it lifts.

   RUN: %clang -fclangir -emit-cir %s -o %t.own.cir
   RUN: wtc-opt %t.own.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=OWN
   RUN: %clang -fclangir -emit-cir -DSHARED %s -o %t.shared.cir
   RUN: wtc-opt %t.shared.cir --wtc-lift-c-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s

   OWN: C queue struct bq lifts (
   CHECK: C queue struct bq not lifted: (c) consumer has an element put into {{.*}}cells{{.*}}, which another thread may reach (a global leads to it)
*/
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

struct fifo {
  int wr, rd;
  void **cell;
  size_t n;
};

static inline int fifo_init(struct fifo *f, size_t cap) {
  f->cell = (void **)malloc(sizeof(void *) * (cap + 1));
  f->n = cap + 1;
  f->wr = f->rd = 0;
  return f->cell == NULL;
}
static inline void fifo_free(struct fifo *f) { free(f->cell); }
static inline int fifo_empty(struct fifo *f) { return f->rd == f->wr; }
static inline int fifo_full(struct fifo *f) { return f->wr == (f->rd - 1 + f->n) % f->n; }
static inline void *fifo_get(struct fifo *f) {
  void *p = NULL;
  if (!fifo_empty(f)) {
    p = f->cell[f->rd];
    f->rd++;
    if (f->rd >= f->n) f->rd = 0;
  }
  return p;
}
static inline int fifo_put(struct fifo *f, void *p) {
  if (fifo_full(f)) return -1;
  f->cell[f->wr] = p;
  f->wr++;
  if (f->wr == f->n) f->wr = 0;
  return 0;
}

struct bq {
  struct fifo ring;
  int senders, closed;
  pthread_mutex_t mu;
  pthread_cond_t can_get, can_put;
};

void bq_init(struct bq *q, size_t cap, int senders) {
  pthread_mutex_init(&q->mu, NULL);
  pthread_cond_init(&q->can_get, NULL);
  pthread_cond_init(&q->can_put, NULL);
  fifo_init(&q->ring, cap);
  q->senders = senders;
  q->closed = 0;
}

void bq_destroy(struct bq *q) {
  pthread_cond_destroy(&q->can_put);
  pthread_cond_destroy(&q->can_get);
  pthread_mutex_destroy(&q->mu);
  fifo_free(&q->ring);
}

static inline int bq_finished(struct bq *q) { return q->closed == q->senders; }

void bq_sender_done(struct bq *q) {
  pthread_mutex_lock(&q->mu);
  q->closed++;
  if (bq_finished(q)) pthread_cond_broadcast(&q->can_get);
  pthread_mutex_unlock(&q->mu);
}

int bq_get_many(struct bq *q, struct fifo *into, size_t max) {
  int i;
  pthread_mutex_lock(&q->mu);
  while (fifo_empty(&q->ring) && !bq_finished(q)) pthread_cond_wait(&q->can_get, &q->mu);
  if (fifo_empty(&q->ring) && bq_finished(q)) {
    pthread_mutex_unlock(&q->mu);
    return -1;
  }
  for (i = 0; i < max && !fifo_empty(&q->ring) && !fifo_full(into); i++) fifo_put(into, fifo_get(&q->ring));
  if (i > 0) pthread_cond_signal(&q->can_put);
  pthread_mutex_unlock(&q->mu);
  return i;
}

int bq_put_many(struct bq *q, struct fifo *from, size_t max) {
  int i;
  pthread_mutex_lock(&q->mu);
  while (fifo_full(&q->ring)) pthread_cond_wait(&q->can_put, &q->mu);
  for (i = 0; i < max && !fifo_full(&q->ring) && !fifo_empty(from); i++)
    fifo_put(&q->ring, fifo_get(from));
  if (i > 0) pthread_cond_signal(&q->can_get);
  pthread_mutex_unlock(&q->mu);
  return i;
}

struct bq q;
void *cells[8];

static void *consumer(void *arg) {
  struct fifo mine;
#if defined(SHARED)
  mine.cell = cells;
  mine.n = 8;
  mine.wr = mine.rd = 0;
#else
  fifo_init(&mine, 7);
#endif
  while (bq_get_many(&q, &mine, 4) >= 0)
    while (fifo_get(&mine)) {}
  return arg;
}

int main(void) {
  static int item;
  struct fifo out;
  pthread_t t;
  bq_init(&q, 4, 1);
  fifo_init(&out, 4);
  pthread_create(&t, NULL, consumer, NULL);
  fifo_put(&out, &item);
  bq_put_many(&q, &out, 4);
  bq_sender_done(&q);
  pthread_join(t, NULL);
  fifo_free(&out);
  bq_destroy(&q);
  return 0;
}
