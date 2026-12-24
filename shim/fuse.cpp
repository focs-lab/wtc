// The runtime behind --wtc-fuse (docs/fuse.md): what the calls the pass
// plants and renames come to. tools/wtc-cc compiles this file with the
// program's WTC_* definitions and links it into a program one consumer of
// which was fused. One per program.
//
//   wtc_fuse_next()               the next std::thread this thread starts is it
//   wtc_fuse_start_thread         std::thread::_M_start_thread
//   wtc_fuse_pushed()             after each push
//   wtc_fuse_point(pop, queue)    before each operation of the consumer's
//   wtc_fuse_found(pop, queue, x) after it: 0 it found nothing, 1 something,
//                                 2 it does not say, 3 one that stays
//   wtc_fuse_errno                __errno_location, asked again after every
//                                 switch: the compiler keeps the other's answer
//   wtc_fuse_errno_now, ..._set   errno read and written, the thread and all
//                                 in one
//   wtc_fuse_stays()              the consumer is never asked to change threads
//   wtc_fuse_go                   in a round of a loop that may be a wait, once
//                                 wtc_fuse_wanted is set
//   wtc_fuse_guard(1), (-1)       around what the consumer does to other queues
//                                 of WTC's own: it stays on its thread
//   wtc_fuse_mutex_..., rwlock_...  locks: who holds one that knows its owner
//                                 stays on his thread
//   wtc_fuse_pthread_self, wtc_fuse_gettid, wtc_fuse_sched_...
//                                 on the coroutine, about the consumer's own
//                                 thread, whichever runs it

#include "../runtime/fuse.hpp"

#include <poll.h>
#include <sys/epoll.h>
#include <sys/select.h>

// std::thread::_State, which is private: what a thread runs, and how it is
// destroyed, in the order of its virtual functions. Not in the unnamed
// namespace: the compiler would see that nothing derives from it there.
namespace wtc_fuse {
struct State {
    virtual ~State() {}
    virtual void _M_run() = 0;
};
}  // namespace wtc_fuse

// Read in each round of the consumer's loops; the compiler has the code for
// that (wtc_fuse_round, tools/wtc-cc), and calls wtc_fuse_go() where it is set.
extern "C" {
__attribute__((visibility("hidden"))) std::atomic<int> wtc_fuse_wanted{0};
}

namespace {

using wtc_fuse::State;

// Ready before any constructor runs: one may start the consumer.
#ifdef __clang__
[[clang::require_constant_initialization]]
#endif
wtc::rt::Fuse consumer{wtc_fuse_wanted};
#ifdef WTC_FUSE_STAYS
// The program is linked with code that is neither the unit's nor the C or C++
// library's (tools/wtc-cc).
struct Stays {
    Stays() { consumer.stay(); }
} stays;
#endif
thread_local bool isNext = false;

// What the consumer's thread runs in place of its own: that, as a coroutine.
struct Fused final : State {
    explicit Fused(State* s) : own(s) {}
    ~Fused() override { delete own; }
    void _M_run() override {
        consumer.live([](void* s) { static_cast<State*>(s)->_M_run(); }, own);
    }
    State* own;
};

}  // namespace

extern "C" {

void wtc_fuse_real_start(void*, State**, void (*)()) __asm__(
    "_ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE");

void wtc_fuse_next() { isNext = true; }

void wtc_fuse_start_thread(void* thread, State** of, void (*depends)()) {
    if (isNext) {
        isNext = false;
        static std::atomic<bool> once{false};
        if (once.exchange(true)) {
            std::fputs("wtc: a fused consumer was started twice\n", stderr);
            std::abort();
        }
        *of = new Fused(*of);
        pthread_atfork(nullptr, nullptr, [] { consumer.forked(); });
    }
    wtc_fuse_real_start(thread, of, depends);
}

void wtc_fuse_pushed() { consumer.pushed(); }
void wtc_fuse_point(int pop, const void* queue) { consumer.point(pop != 0, queue); }

void wtc_fuse_found(int pop, const void* queue, int what) { consumer.found(pop != 0, queue, what); }
void wtc_fuse_stays() { consumer.stay(); }
void wtc_fuse_go() { consumer.round(); }
void wtc_fuse_guard(int by) { consumer.owns(by); }
int* wtc_fuse_errno() { return &errno; }
int wtc_fuse_errno_now() { return errno; }
void wtc_fuse_errno_set(int e) { errno = e; }

// A lock that knows its owner is to be let go by the thread that took it; the
// consumer is not taken to another while it has one. A plain mutex does not
// look who comes.
static bool knowsOwner(const pthread_mutex_t* m) {
    const int kind = m->__data.__kind & 127;
    return kind != PTHREAD_MUTEX_TIMED_NP && kind != PTHREAD_MUTEX_ADAPTIVE_NP;
}
// Who holds it may wait for the thread the consumer is on. So it waits in
// rounds there, and lets others run where there are more threads than
// processors.
int wtc_fuse_mutex_lock(pthread_mutex_t* m) {
    if (knowsOwner(m)) {
        consumer.owns(1);
        return pthread_mutex_lock(m);
    }
    for (int i = 0; consumer.movable(); ++i) {
        const int r = pthread_mutex_trylock(m);
        if (r != EBUSY) return r;
        consumer.round();
        if (i < 1000) __builtin_ia32_pause();
        else sched_yield();
    }
    return pthread_mutex_lock(m);
}
int wtc_fuse_mutex_trylock(pthread_mutex_t* m) {
    if (!knowsOwner(m)) return pthread_mutex_trylock(m);
    consumer.owns(1);
    const int r = pthread_mutex_trylock(m);
    if (r) consumer.owns(-1);
    return r;
}
int wtc_fuse_mutex_unlock(pthread_mutex_t* m) {
    const bool knows = knowsOwner(m);
    const int r = pthread_mutex_unlock(m);
    if (knows && r == 0) consumer.owns(-1);
    consumer.round();
    return r;
}
#define WTC_FUSE_RWLOCK(what)                                 \
    int wtc_fuse_rwlock_##what(pthread_rwlock_t* l) {         \
        consumer.owns(1);                                     \
        const int r = pthread_rwlock_##what(l);               \
        if (r) consumer.owns(-1);                             \
        return r;                                             \
    }
WTC_FUSE_RWLOCK(rdlock)
WTC_FUSE_RWLOCK(tryrdlock)
WTC_FUSE_RWLOCK(wrlock)
WTC_FUSE_RWLOCK(trywrlock)
#undef WTC_FUSE_RWLOCK
int wtc_fuse_rwlock_unlock(pthread_rwlock_t* l) {
    const int r = pthread_rwlock_unlock(l);
    consumer.owns(-1);
    consumer.round();
    return r;
}

int wtc_fuse_pthread_sigmask(int how, const sigset_t* set, sigset_t* old) {
    return wtc::rt::Fuse::masking([&] { return pthread_sigmask(how, set, old); });
}
int wtc_fuse_sigprocmask(int how, const sigset_t* set, sigset_t* old) {
    return wtc::rt::Fuse::masking([&] { return sigprocmask(how, set, old); });
}

pthread_t wtc_fuse_pthread_self() { return consumer.self(); }
pid_t wtc_fuse_gettid() {
    const pid_t own = consumer.id();
    return own ? own : static_cast<pid_t>(syscall(SYS_gettid));
}
int wtc_fuse_sched_setaffinity(pid_t t, size_t n, const cpu_set_t* set) {
    return sched_setaffinity(t ? t : consumer.id(), n, set);
}
int wtc_fuse_sched_getaffinity(pid_t t, size_t n, cpu_set_t* set) {
    return sched_getaffinity(t ? t : consumer.id(), n, set);
}
// Where the consumer says that it has nothing to do.
int wtc_fuse_sched_yield() { return consumer.rest(false) ? 0 : sched_yield(); }
unsigned wtc_fuse_sleep(unsigned seconds) { return consumer.rest(true), sleep(seconds); }
int wtc_fuse_usleep(useconds_t us) { return consumer.rest(true), usleep(us); }
int wtc_fuse_nanosleep(const timespec* t, timespec* left) { return consumer.rest(true), nanosleep(t, left); }
int wtc_fuse_clock_nanosleep(clockid_t c, int flags, const timespec* t, timespec* left) {
    return consumer.rest(true), clock_nanosleep(c, flags, t, left);
}
// These wait for the outside too, but no longer than they are told; with no
// time given they only ask.
int wtc_fuse_poll(pollfd* f, nfds_t n, int ms) { return consumer.rest(ms != 0), poll(f, n, ms); }
int wtc_fuse_ppoll(pollfd* f, nfds_t n, const timespec* t, const sigset_t* s) {
    return consumer.rest(!t || t->tv_sec || t->tv_nsec), ppoll(f, n, t, s);
}
int wtc_fuse_select(int n, fd_set* r, fd_set* w, fd_set* e, timeval* t) {
    return consumer.rest(!t || t->tv_sec || t->tv_usec), select(n, r, w, e, t);
}
int wtc_fuse_pselect(int n, fd_set* r, fd_set* w, fd_set* e, const timespec* t, const sigset_t* s) {
    return consumer.rest(!t || t->tv_sec || t->tv_nsec), pselect(n, r, w, e, t, s);
}
int wtc_fuse_epoll_wait(int d, epoll_event* e, int n, int ms) { return consumer.rest(ms != 0), epoll_wait(d, e, n, ms); }
int wtc_fuse_epoll_pwait(int d, epoll_event* e, int n, int ms, const sigset_t* s) {
    return consumer.rest(ms != 0), epoll_pwait(d, e, n, ms, s);
}
int wtc_fuse_sched_getscheduler(pid_t t) { return sched_getscheduler(t ? t : consumer.id()); }
int wtc_fuse_sched_getparam(pid_t t, sched_param* p) { return sched_getparam(t ? t : consumer.id(), p); }

}  // extern "C"
