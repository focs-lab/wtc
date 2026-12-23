// Model-checking configurations of the segmented queues (segment_queue.hpp,
// spmc_queue.hpp) with their real hazard pointers (hazard.hpp), on segments
// of two cells, for GenMC's RC11 mode, run by run.sh in this directory.
//
// Main pushes PRE elements and pops POPS of them, then P producers push N
// elements each while M consumers make TRIES pops each, then main drains. Checked in every
// execution: every element comes out once, each consumer sees each
// producer's elements in order, no read of a freed segment and no race on
// an element's cell. With EMPTY the producer raises a flag after its last
// push, and a pop that began after seeing the flag may not answer empty
// while elements are left.
//
//   segment_one_*    the single-consumer form (mpsc)
//   segment_many_*   the multi-consumer form (generic)
//   segment_jiffy_*  the single-consumer form with the one-counter push;
//                    _mark with no try at protecting the tail, so that every
//                    push publishes the queue's mark instead
//   spmc_*           spmc_queue
//
// In *_retire, *_mark and segment_many_share segments are retired while a
// push or a pop of another thread may be reading them.
//
// Compiled with CONFIG set to one of the below (run.sh does).
#define WTC_MODEL_HAZARD 1

#define segment_one_retire 1
#define segment_one_empty 2
#define segment_many_retire 3
#define segment_many_empty 4
#define segment_many_pops 5
#define segment_many_share 11
#define segment_jiffy_retire 6
#define segment_jiffy_empty 7
#define segment_jiffy_mark 8
#define spmc_empty 9
#define spmc_retire 10

#if CONFIG == segment_jiffy_mark
#define WTC_TEST_PROTECT_TRIES 0
#endif
#include "genmc_env.hpp"
#include "segment_queue.hpp"
#include "spmc_queue.hpp"

using one = wtc::rt::segment_queue<int, false, 2>;
using many = wtc::rt::segment_queue<int, true, 2>;
using jiffy = wtc::rt::segment_queue<int, false, 2, 64, wtc::rt::no_hooks, true>;
using spmc = wtc::rt::spmc_queue<int, 2>;

#if CONFIG == segment_one_retire
using queue = one;
enum { PRE = 1, POPS = 0, P = 2, N = 2, M = 1, TRIES = 3, EMPTY = 0 };
#elif CONFIG == segment_one_empty
using queue = one;
enum { PRE = 0, POPS = 0, P = 1, N = 3, M = 1, TRIES = 3, EMPTY = 1 };
#elif CONFIG == segment_many_retire
using queue = many;
enum { PRE = 1, POPS = 0, P = 2, N = 1, M = 1, TRIES = 3, EMPTY = 0 };
#elif CONFIG == segment_many_empty
using queue = many;
enum { PRE = 0, POPS = 0, P = 1, N = 3, M = 1, TRIES = 2, EMPTY = 1 };
#elif CONFIG == segment_many_pops
using queue = many;
enum { PRE = 0, POPS = 0, P = 1, N = 2, M = 2, TRIES = 1, EMPTY = 0 };
#elif CONFIG == segment_many_share
using queue = many;
enum { PRE = 3, POPS = 1, P = 1, N = 1, M = 2, TRIES = 1, EMPTY = 0 };
#elif CONFIG == segment_jiffy_retire
using queue = jiffy;
enum { PRE = 0, POPS = 0, P = 2, N = 2, M = 1, TRIES = 2, EMPTY = 0 };
#elif CONFIG == segment_jiffy_empty
using queue = jiffy;
enum { PRE = 0, POPS = 0, P = 1, N = 3, M = 1, TRIES = 3, EMPTY = 1 };
#elif CONFIG == segment_jiffy_mark
using queue = jiffy;
enum { PRE = 2, POPS = 0, P = 1, N = 1, M = 1, TRIES = 4, EMPTY = 0 };
#elif CONFIG == spmc_empty
using queue = spmc;
enum { PRE = 0, POPS = 0, P = 1, N = 3, M = 1, TRIES = 3, EMPTY = 1 };
#elif CONFIG == spmc_retire
using queue = spmc;
enum { PRE = 3, POPS = 1, P = 1, N = 0, M = 2, TRIES = 1, EMPTY = 0 };
#else
#error "CONFIG: one of the configurations listed at the top"
#endif

static queue* q;
static int popped[M][TRIES], npopped[M];
static std::atomic<int> pushed_all{0};

static void* producer(void* a) {
    const int id = static_cast<int>(reinterpret_cast<uintptr_t>(a));
    bind(1 + id);
    for (int i = 0; i < N; ++i) q->push((id + 1) * 10 + i);
    if (EMPTY) pushed_all.store(1, std::memory_order_release);
    return nullptr;
}

static void* consumer(void* a) {
    const int id = static_cast<int>(reinterpret_cast<uintptr_t>(a));
    bind(1 + P + id);
    for (int i = 0; i < TRIES; ++i) {
        const bool all = EMPTY && pushed_all.load(std::memory_order_acquire);
        int v;
        if (q->try_pop(v)) popped[id][npopped[id]++] = v;
        else assert(!(all && npopped[id] < PRE + N) && "empty with a finished push's element queued");
    }
    return nullptr;
}

// Element v, popped after those last[] names: once, and in its producer's
// order.
static bool seen[P + 1][10];
static void take(int v, int* last) {
    const int from = v / 10, seq = v % 10;
    assert(!seen[from][seq] && "an element twice");
    seen[from][seq] = true;
    assert(seq > last[from] && "a producer's elements out of order");
    last[from] = seq;
}

int main() {
    setup(1 + P + M);
    q = new queue;
    for (int i = 0; i < PRE; ++i) q->push(i);
    for (int i = 0, v; i < POPS; ++i) {
        assert(q->try_pop(v) && v == i);
        seen[0][i] = true;
    }
    pthread_t p[P], c[M];
    for (int i = 0; i < P; ++i) pthread_create(&p[i], nullptr, producer, reinterpret_cast<void*>(uintptr_t(i)));
    for (int i = 0; i < M; ++i) pthread_create(&c[i], nullptr, consumer, reinterpret_cast<void*>(uintptr_t(i)));
    for (int i = 0; i < P; ++i) pthread_join(p[i], nullptr);
    for (int i = 0; i < M; ++i) pthread_join(c[i], nullptr);
    int total = POPS;
    for (int m = 0; m < M; ++m) {
        int last[P + 1];
        for (int i = 0; i <= P; ++i) last[i] = -1;
        for (int j = 0; j < npopped[m]; ++j, ++total) take(popped[m][j], last);
    }
    int last[P + 1], v;
    for (int i = 0; i <= P; ++i) last[i] = -1;
    for (; total < PRE + P * N; ++total) {
        const bool got = q->try_pop(v);
        assert(got && "an element lost");
        take(v, last);
    }
    assert(!q->try_pop(v));
    delete q;
    return 0;
}
