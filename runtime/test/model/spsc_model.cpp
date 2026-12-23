// Model-checking configurations of the single-producer rings with one
// consumer (spsc_ring.hpp), on blocks of two slots, for GenMC's RC11 mode,
// run by run.sh in this directory. The slots are written and read without
// atomics, so GenMC reports a race if one is reused or read too early.
//
//   spsc_fifo      five pushes, five tries: every element once, in order;
//                  the ring inserts blocks
//   spsc_reuse     the same after two laps in which the blocks were filled
//                  and drained, three pushes, three tries: blocks are reused
//   spsc_insert    seven pushes, three tries: the producer comes round to
//                  the block the consumer has just left and inserts a new
//                  one after it
//   spsc_borrow    as spsc_fifo, the elements lent in place
//
// Compiled with CONFIG set to one of the above (run.sh does).
#include "genmc_env.hpp"
#include "spsc_ring.hpp"

#define spsc_fifo 1
#define spsc_reuse 2
#define spsc_borrow 3
#define spsc_insert 4

#if CONFIG == spsc_fifo || CONFIG == spsc_borrow
enum { WARM = 0, N = 5, TRIES = 5 };
#elif CONFIG == spsc_reuse
enum { WARM = 4, N = 3, TRIES = 3 };
#elif CONFIG == spsc_insert
enum { WARM = 0, N = 7, TRIES = 3 };
#else
#error "CONFIG: one of the configurations listed at the top"
#endif
using queue = wtc::rt::spsc_ring<int, 2>;
static queue* q;
static int next = 1;

static void* producer(void*) {
    for (int i = 1; i <= N; ++i) q->push(i);
    return nullptr;
}
static void* consumer(void*) {
    for (int i = 0; i < TRIES; ++i) {
#if CONFIG == spsc_borrow
        if (int* e = q->try_pop_borrow()) assert(*e == next++);
#else
        int v;
        if (q->try_pop(v)) assert(v == next++);
#endif
    }
    return nullptr;
}
int main() {
    q = new queue;
    int v;
    for (int i = 0; i < WARM; ++i) {
        q->push(0);
        assert(q->try_pop(v));
    }
    pthread_t p, c;
    pthread_create(&p, nullptr, producer, nullptr);
    pthread_create(&c, nullptr, consumer, nullptr);
    pthread_join(p, nullptr);
    pthread_join(c, nullptr);
    while (q->try_pop(v)) assert(v == next++);
    assert(next == N + 1 && "an element lost");
    delete q;
    return 0;
}
