// Model-checking configurations of the eventcount (waiter.hpp) on the park
// policy, over a modelled futex, for GenMC's RC11 mode, run by run.sh in
// this directory. Each producer publishes one element, with a release and
// no more, and notifies; each consumer waits for one. A wake-up is lost
// when every producer is done, no consumer is running, and one sleeps with
// an element left for it: checked wherever the last of them stops.
//
//   waiter_one    one producer, one consumer, in wait()
//   waiter_step   the same through begin, step and end
//   waiter_two    one producer, two consumers: one of them sleeps for ever,
//                 as it should, so every execution counts as blocked
//
// Compiled with CONFIG set to one of the above (run.sh does).
#include "genmc_env.hpp"
#include <ctime>
#include <linux/futex.h>
#include <sys/syscall.h>

#define waiter_one 1
#define waiter_step 2
#define waiter_two 3

#if CONFIG == waiter_one || CONFIG == waiter_step
enum { PRODUCERS = 1, WAITERS = 1 };
#elif CONFIG == waiter_two
enum { PRODUCERS = 1, WAITERS = 2 };
#else
#error "CONFIG: one of the configurations listed at the top"
#endif

static long model_syscall(long, std::uint32_t*, int op, unsigned v, void*, void*, int);
static long model_syscall(long, int, unsigned long, void*) { return 0; }
static long model_syscall(long, int) { return 0; }
#define syscall(...) model_syscall(__VA_ARGS__)
#include "waiter.hpp"

// The kernel's lock on the futex's queue, and under it who sleeps, first
// come first woken.
static pthread_mutex_t kernel = PTHREAD_MUTEX_INITIALIZER;
enum { RUNNING, ASLEEP, DONE };
static int state[WAITERS], sleeper[WAITERS], sleepers, producers_done, taken;
static std::atomic<int> woken[WAITERS];
static thread_local int me;

static void check_quiet() {  // under kernel
    if (producers_done != PRODUCERS) return;
    bool asleep = false;
    for (int i = 0; i < WAITERS; ++i) {
        if (state[i] == RUNNING) return;
        asleep = asleep || state[i] == ASLEEP;
    }
    assert(!(asleep && taken < PRODUCERS) && "lost wake-up");
}

static long model_syscall(long, std::uint32_t* word, int op, unsigned v, void*, void*, int) {
    pthread_mutex_lock(&kernel);
    if (op == FUTEX_WAIT_PRIVATE) {
        if (reinterpret_cast<std::atomic<std::uint32_t>*>(word)->load(std::memory_order_relaxed) != v) {
            pthread_mutex_unlock(&kernel);
            return -1;
        }
        state[me] = ASLEEP;
        sleeper[sleepers++] = me;
        check_quiet();
        pthread_mutex_unlock(&kernel);
        __VERIFIER_assume(woken[me].load(std::memory_order_acquire));
        woken[me].store(0, std::memory_order_relaxed);
        return 0;
    }
    int k = 0;
    for (; k < sleepers && k < static_cast<int>(v); ++k) {
        state[sleeper[k]] = RUNNING;
        woken[sleeper[k]].store(1, std::memory_order_release);
    }
    for (int j = k; j < sleepers; ++j) sleeper[j - k] = sleeper[j];
    sleepers -= k;
    pthread_mutex_unlock(&kernel);
    return k;
}

static wtc::rt::waiter* w;
// The least queue: a count published, and one claimed.
static std::atomic<int> tail{0}, head{0};
static bool pop() {
    int h = head.load(std::memory_order_relaxed);
    for (;;) {
        if (h >= tail.load(std::memory_order_acquire)) return false;
        if (head.compare_exchange_strong(h, h + 1, std::memory_order_relaxed)) return true;
    }
}

static void* producer(void*) {
    tail.fetch_add(1, std::memory_order_release);
    w->notify(1);
    pthread_mutex_lock(&kernel);
    ++producers_done;
    check_quiet();
    pthread_mutex_unlock(&kernel);
    return nullptr;
}
static void* consumer(void* a) {
    me = static_cast<int>(reinterpret_cast<uintptr_t>(a));
#if CONFIG == waiter_step
    wtc::rt::waiter::state s;
    w->begin(s);
    while (!pop()) w->step(s);
    w->end(s);
#else
    const bool got = w->wait([] { return pop(); });
    assert(got);
#endif
    pthread_mutex_lock(&kernel);
    state[me] = DONE;
    ++taken;
    check_quiet();
    pthread_mutex_unlock(&kernel);
    return nullptr;
}
int main() {
    w = new wtc::rt::waiter(wtc::rt::wait_policy::park);
    pthread_t p[PRODUCERS], c[WAITERS];
    for (int i = 0; i < WAITERS; ++i)
        pthread_create(&c[i], nullptr, consumer, reinterpret_cast<void*>(uintptr_t(i)));
    for (int i = 0; i < PRODUCERS; ++i) pthread_create(&p[i], nullptr, producer, nullptr);
    for (int i = 0; i < WAITERS; ++i) pthread_join(c[i], nullptr);
    for (int i = 0; i < PRODUCERS; ++i) pthread_join(p[i], nullptr);
    return 0;
}
