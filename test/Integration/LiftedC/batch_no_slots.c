/* A batch from a caller's ring of no slots moves nothing, as the original's
   does, whose test for an empty ring compares the indices. The runtime
   counted the ring's elements modulo its slots, and divided by zero.

   RUN: %wtc_cc --lift -O1 -DWTC_CHECK %s -o %t.exe 2>&1 | FileCheck %s
   RUN: %t.exe | FileCheck %s --check-prefix=OUT
   RUN: %wtc_cc -O1 --no-lift %s -o %t.orig.exe
   RUN: %t.orig.exe | FileCheck %s --check-prefix=OUT

   CHECK: C queue struct bq lifted (
   OUT: moved 0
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

int main(void) {
  struct bq q;
  struct fifo none, one;
  bq_init(&q, 4, 1);
  none.cell = NULL;
  none.n = 0;
  none.wr = none.rd = 0;
  printf("moved %d\n", bq_put_many(&q, &none, 8));
  fifo_init(&one, 1);
  bq_sender_done(&q);
  bq_get_many(&q, &one, 1);
  fifo_free(&one);
  bq_destroy(&q);
  return 0;
}
