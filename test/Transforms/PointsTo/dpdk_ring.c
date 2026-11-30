/* DPDK's rings are registered by name (LibraryModels.h): rte_ring_lookup
   finds, from any file, the ring rte_ring_create made, so the ring is the
   outside's, and what the program enqueues reaches it.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
struct rte_ring { void *slot[8]; };
struct rte_ring *rte_ring_create(const char *, unsigned, int, unsigned);
int x;
void consumer_in_other_file(void);   /* calls rte_ring_lookup("q") and dequeues */
static inline void enqueue(struct rte_ring *r, void *o) { r->slot[0] = o; }
int main(void) {
  struct rte_ring *r = rte_ring_create("q", 8, 0, 0);
  enqueue(r, &x);
  consumer_in_other_file();
  return 0;
}

// CHECK-DAG: points-to: main.r -> {outside}{{$}}
// CHECK: points-to: the outside names {@.str, @x, outside}{{$}}
