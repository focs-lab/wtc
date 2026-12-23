// Model-checking configurations of the bounded ring (bounded_ring.hpp), for
// GenMC's RC11 mode, run by run.sh in this directory: P producers make N
// tries each and M consumers TRIES each on a queue of capacity CAP. Every
// element accepted comes out once, a consumer sees each producer's in
// order, and at most CAP are left; with COUNTS, a push is refused only if
// the queue may have been full at some point inside the call, and accepted
// only if it may have had room.
//
//   bounded_spsc      one producer, one consumer, split counters
//   bounded_settled   the same, each side publishing after its cell's step
//   bounded_full      two producers and a consumer, split: refusals exact
//   bounded_room      the same with room for both: no push is refused
//   bounded_empty     a producer and two consumers, split
//   bounded_packed    a producer and a consumer on the packed counters
//
// Compiled with CONFIG set to one of the above (run.sh does).
#include "genmc_env.hpp"
#include "bounded_ring.hpp"

#define bounded_spsc 1
#define bounded_settled 2
#define bounded_full 3
#define bounded_empty 4
#define bounded_packed 5
#define bounded_room 6

#if CONFIG == bounded_spsc
enum { CAP = 1, P = 1, N = 3, M = 1, TRIES = 3, COUNTS = 1, PACKED = 0, SETTLED = 0 };
#elif CONFIG == bounded_settled
enum { CAP = 1, P = 1, N = 3, M = 1, TRIES = 3, COUNTS = 1, PACKED = 0, SETTLED = 1 };
#elif CONFIG == bounded_full
enum { CAP = 1, P = 2, N = 1, M = 1, TRIES = 1, COUNTS = 1, PACKED = 0, SETTLED = 0 };
#elif CONFIG == bounded_room
enum { CAP = 2, P = 2, N = 1, M = 1, TRIES = 1, COUNTS = 1, PACKED = 0, SETTLED = 0 };
#elif CONFIG == bounded_empty
enum { CAP = 2, P = 1, N = 2, M = 2, TRIES = 1, COUNTS = 0, PACKED = 0, SETTLED = 0 };
#elif CONFIG == bounded_packed
enum { CAP = 1, P = 1, N = 2, M = 1, TRIES = 2, COUNTS = 1, PACKED = 1, SETTLED = 0 };
#else
#error "CONFIG: one of the configurations listed at the top"
#endif

using queue = wtc::rt::bounded_ring<int>;
static queue* q;
static std::atomic<int> pushes_begun{0}, pushes_done{0}, pops_begun{0}, pops_done{0};
static int pushed[P], popped[M][TRIES], npopped[M];
static constexpr auto sc = std::memory_order_seq_cst;

static void* producer(void* a) {
    const int id = static_cast<int>(reinterpret_cast<uintptr_t>(a));
    for (int i = 0; i < N; ++i) {
        const int v = id * 10 + pushed[id];
        if (!COUNTS) {
            if (q->try_push(v)) ++pushed[id];
            continue;
        }
        // Refused: the pushes begun by now less the pops done before the
        // call are at least CAP. Accepted: the pushes done by now less the
        // pops begun are at most CAP.
        const int out = pops_done.load(sc);
        pushes_begun.fetch_add(1, sc);
        if (q->try_push(v)) {
            ++pushed[id];
            const int in = pushes_done.fetch_add(1, sc) + 1;
            assert(in - pops_begun.load(sc) <= CAP && "past the capacity");
        } else {
            const int in = pushes_begun.fetch_sub(1, sc) - 1;
            assert(in - out >= CAP && "refused with room");
        }
    }
    return nullptr;
}
static void* consumer(void* a) {
    const int id = static_cast<int>(reinterpret_cast<uintptr_t>(a));
    for (int i = 0; i < TRIES; ++i) {
        if (COUNTS) pops_begun.fetch_add(1, sc);
        if (q->consume([&](int&& v) noexcept { popped[id][npopped[id]] = v; })) {
            ++npopped[id];
            if (COUNTS) pops_done.fetch_add(1, sc);
        }
    }
    return nullptr;
}

static bool seen[P][N];
static void take(int v, int* last) {
    const int from = v / 10, seq = v % 10;
    assert(from < P && seq < N && !seen[from][seq] && "an element twice, or not whole");
    seen[from][seq] = true;
    assert(seq > last[from] && "a producer's elements out of order");
    last[from] = seq;
}
int main() {
    q = new queue(CAP, P > 1, M > 1, false, PACKED, SETTLED);
    pthread_t p[P], c[M];
    for (int i = 0; i < P; ++i) pthread_create(&p[i], nullptr, producer, reinterpret_cast<void*>(uintptr_t(i)));
    for (int i = 0; i < M; ++i) pthread_create(&c[i], nullptr, consumer, reinterpret_cast<void*>(uintptr_t(i)));
    for (int i = 0; i < P; ++i) pthread_join(p[i], nullptr);
    for (int i = 0; i < M; ++i) pthread_join(c[i], nullptr);
    for (int m = 0; m < M; ++m) {
        int last[P];
        for (int i = 0; i < P; ++i) last[i] = -1;
        for (int j = 0; j < npopped[m]; ++j) take(popped[m][j], last);
    }
    int left = 0, last[P];
    for (int i = 0; i < P; ++i) last[i] = -1;
    while (q->consume([&](int&& v) noexcept { take(v, last); })) ++left;
    assert(left <= CAP);
    for (int i = 0; i < P; ++i)
        for (int s = 0; s < pushed[i]; ++s) assert(seen[i][s] && "an element lost");
    delete q;
    return 0;
}
