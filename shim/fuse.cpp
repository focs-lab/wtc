// The runtime behind --wtc-fuse (docs/fuse.md): what the calls the pass
// plants and renames come to. tools/wtc-cc compiles this file with the
// program's WTC_* definitions and links it into a program one consumer of
// which was fused. One per program.
//
//   wtc_fuse_next(which)          the next std::thread this thread starts is it
//   wtc_fuse_start_thread         std::thread::_M_start_thread
//   wtc_fuse_pushed(which)        after each push
//   wtc_fuse_point(pop, queue)    before each operation of the consumer's
//   wtc_fuse_found(pop, queue, x) after it: 0 it found nothing, 1 something,
//                                 2 it does not say, 3 one that stays
//   wtc_fuse_errno                __errno_location, asked again after every
//                                 switch: the compiler keeps the other's answer
//   wtc_fuse_errno_now, ..._set   errno read and written, the thread and all
//                                 in one
//   wtc_fuse_stays(which)         the consumer is never asked to change threads
//   wtc_fuse_go                   in a round of a loop that may be a wait, once
//                                 wtc_fuse_wanted is set
//   wtc_fuse_guard(1), (-1)       around what the consumer does to other queues
//                                 of WTC's own: it stays on its thread
//   wtc_fuse_mutex_..., rwlock_...  locks: who waits for one goes to his own
//                                 thread, and who holds one that knows its
//                                 owner stays where he is
//   wtc_fuse_pthread_self, wtc_fuse_gettid, wtc_fuse_sched_...
//                                 on the coroutine, about the consumer's own
//                                 thread, whichever runs it

#include "../runtime/fuse.hpp"

#include <cstdarg>
#include <cstdlib>
#include <err.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/uio.h>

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

// The consumers, by the number the pass gave each. Ready before any
// constructor runs: one may start a consumer.
constexpr int kMost = 8;
#ifdef __clang__
[[clang::require_constant_initialization]]
#endif
wtc::rt::Fuse consumers[kMost] = {
    wtc::rt::Fuse{wtc_fuse_wanted}, wtc::rt::Fuse{wtc_fuse_wanted}, wtc::rt::Fuse{wtc_fuse_wanted}, wtc::rt::Fuse{wtc_fuse_wanted},
    wtc::rt::Fuse{wtc_fuse_wanted}, wtc::rt::Fuse{wtc_fuse_wanted}, wtc::rt::Fuse{wtc_fuse_wanted}, wtc::rt::Fuse{wtc_fuse_wanted}};
std::atomic<int> howMany{0};  // one more than the last that was started

// Whose code this is: one may push to another's queue, and run it on top.
wtc::rt::Fuse* current() {
    for (int i = 0, n = howMany.load(std::memory_order_acquire); i < n; ++i)
        if (consumers[i].runs()) return &consumers[i];
    return nullptr;
}
#ifdef WTC_FUSE_STAYS
// The program is linked with code that is neither the unit's nor the C or C++
// library's (tools/wtc-cc).
struct Stays {
    Stays() {
        for (auto& c : consumers) c.stay();
    }
} stays;
#endif
thread_local int next = -1;

// What the consumer's thread runs in place of its own: that, as a coroutine.
struct Fused final : State {
    Fused(State* s, wtc::rt::Fuse& f) : own(s), fuse(f) {}
    ~Fused() override { delete own; }
    void _M_run() override {
        fuse.live([](void* s) { static_cast<State*>(s)->_M_run(); }, own);
    }
    State* own;
    wtc::rt::Fuse& fuse;
};

// For the consumer whose code calls this, if one does.
void owns(int by) {
    if (auto* c = current()) c->owns(by);
}
bool rest(bool longer) {
    auto* c = current();
    return c && c->rest(longer);
}
void beforeInput() {
    if (auto* c = current()) c->beforeInput(true);
}
// Of a descriptor it can be asked whether something has come: a consumer that
// reads one byte for each element, as from a semaphore, waits as well when it
// has found the last.
void beforeInput(int d) {
    auto* c = current();
    if (!c) return;
    const int error = errno;
    pollfd f{d, POLLIN, 0};
    const bool waits = poll(&f, 1, 0) == 0;
    errno = error;
    c->beforeInput(waits, true);
}
void round() {
    if (auto* c = current()) c->round();
}
bool movable() {
    auto* c = current();
    return c && c->movable();
}
pid_t id() {
    auto* c = current();
    return c ? c->id() : 0;
}


// A lock that knows its owner is to be let go by the thread that took it; the
// consumer is not taken to another while it has one. A plain mutex does not
// look who comes.
bool knowsOwner(const pthread_mutex_t* m) {
    const int kind = m->__data.__kind & 127;
    return kind != PTHREAD_MUTEX_TIMED_NP && kind != PTHREAD_MUTEX_ADAPTIVE_NP;
}
// Who holds it may wait for the thread the consumer is on. So it waits in
// rounds there, trying, and in one of them goes to its own thread, where it
// may sleep. It has the lock on neither side of that, so whoever the lock
// takes for its owner is the thread that comes to let it go. With one that
// knows its owner in its hands it cannot go: the pass refuses it where it may
// wait then.
bool taken(int r) { return r == 0 || r == EOWNERDEAD; }  // of one who died, but taken
template <class Try>
int attempt(bool owned, Try call) {
    // Counted before it is there: a signal's handler may run the same code.
    if (owned) owns(1);
    const int r = call();
    if (owned && !taken(r)) owns(-1);
    return r;
}
template <class Try, class Wait>
int take(bool owned, Try tries, Wait waits, clockid_t clock = CLOCK_REALTIME, const timespec* until = nullptr) {
    for (int i = 0; movable(); ++i) {
        const int r = attempt(owned, tries);
        if (r != EBUSY) return r;
        if (until) {  // what has passed, or is no time, is said by the call itself
            timespec now;
            if (until->tv_nsec < 0 || until->tv_nsec >= 1'000'000'000 || clock_gettime(clock, &now) || now.tv_sec > until->tv_sec ||
                (now.tv_sec == until->tv_sec && now.tv_nsec >= until->tv_nsec))
                break;
        }
        round();
        if (i < 1000) __builtin_ia32_pause();
        else sched_yield();
    }
    return attempt(owned, waits);
}

}  // namespace

extern "C" {

void wtc_fuse_real_start(void*, State**, void (*)()) __asm__(
    "_ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE");

void wtc_fuse_next(int which) { next = which; }

void wtc_fuse_start_thread(void* thread, State** of, void (*depends)()) {
    if (next >= 0) {
        const int which = next;
        next = -1;
        static std::atomic<unsigned> begun{0};
        if (begun.fetch_or(1u << which) & 1u << which) {
            std::fputs("wtc: a fused consumer was started twice\n", stderr);
            std::abort();
        }
        *of = new Fused(*of, consumers[which]);
        int n = howMany.load(std::memory_order_relaxed);
        while (n <= which && !howMany.compare_exchange_weak(n, which + 1, std::memory_order_acq_rel)) {}
        static std::atomic<bool> once{false};
        if (!once.exchange(true))
            pthread_atfork(nullptr, nullptr, [] {
                for (auto& c : consumers) c.forked();
            });
    }
    wtc_fuse_real_start(thread, of, depends);
}

void wtc_fuse_pushed(int which) {
    consumers[which].pushed([] { return current() != nullptr; });
}
void wtc_fuse_point(int pop, const void* queue) {
    if (auto* c = current()) c->point(pop != 0, queue);
}

void wtc_fuse_found(int pop, const void* queue, int what) {
    if (auto* c = current()) c->found(pop != 0, queue, what);
}
void wtc_fuse_stays(int which) { consumers[which].stay(); }
void wtc_fuse_go() { round(); }
void wtc_fuse_guard(int by) { owns(by); }
int* wtc_fuse_errno() { return &errno; }
int wtc_fuse_errno_now() { return errno; }
void wtc_fuse_errno_set(int e) { errno = e; }

int wtc_fuse_mutex_lock(pthread_mutex_t* m) {
    return take(knowsOwner(m), [=] { return pthread_mutex_trylock(m); }, [=] { return pthread_mutex_lock(m); });
}
int wtc_fuse_mutex_timedlock(pthread_mutex_t* m, const timespec* t) {
    return take(knowsOwner(m), [=] { return pthread_mutex_trylock(m); }, [=] { return pthread_mutex_timedlock(m, t); }, CLOCK_REALTIME, t);
}
int wtc_fuse_mutex_clocklock(pthread_mutex_t* m, clockid_t c, const timespec* t) {
    return take(knowsOwner(m), [=] { return pthread_mutex_trylock(m); }, [=] { return pthread_mutex_clocklock(m, c, t); }, c, t);
}
int wtc_fuse_mutex_trylock(pthread_mutex_t* m) {
    return attempt(knowsOwner(m), [=] { return pthread_mutex_trylock(m); });
}
int wtc_fuse_mutex_unlock(pthread_mutex_t* m) {
    const bool knows = knowsOwner(m);
    const int r = pthread_mutex_unlock(m);
    if (knows && r == 0) owns(-1);
    round();
    return r;
}
#define WTC_FUSE_RWLOCK(kind)                                                                                                  \
    int wtc_fuse_rwlock_##kind(pthread_rwlock_t* l) {                                                                          \
        return take(true, [=] { return pthread_rwlock_try##kind(l); }, [=] { return pthread_rwlock_##kind(l); });              \
    }                                                                                                                          \
    int wtc_fuse_rwlock_try##kind(pthread_rwlock_t* l) {                                                                       \
        return attempt(true, [=] { return pthread_rwlock_try##kind(l); });                                                     \
    }                                                                                                                          \
    int wtc_fuse_rwlock_timed##kind(pthread_rwlock_t* l, const timespec* t) {                                                  \
        return take(true, [=] { return pthread_rwlock_try##kind(l); }, [=] { return pthread_rwlock_timed##kind(l, t); },       \
                    CLOCK_REALTIME, t);                                                                                        \
    }                                                                                                                          \
    int wtc_fuse_rwlock_clock##kind(pthread_rwlock_t* l, clockid_t c, const timespec* t) {                                     \
        return take(true, [=] { return pthread_rwlock_try##kind(l); }, [=] { return pthread_rwlock_clock##kind(l, c, t); }, c, \
                    t);                                                                                                        \
    }
WTC_FUSE_RWLOCK(rdlock)
WTC_FUSE_RWLOCK(wrlock)
#undef WTC_FUSE_RWLOCK
int wtc_fuse_rwlock_unlock(pthread_rwlock_t* l) {
    const int r = pthread_rwlock_unlock(l);
    owns(-1);
    round();
    return r;
}

// What is destroyed at the end may wait for the producer, so the consumer ends
// the program on its own thread.
void wtc_fuse_exit(int status) { rest(true), exit(status); }
void wtc_fuse_quick_exit(int status) { rest(true), quick_exit(status); }
void wtc_fuse_err(int status, const char* format, ...) {
    const int error = errno;
    rest(true);
    errno = error;
    va_list l;
    va_start(l, format);
    verr(status, format, l);
}
void wtc_fuse_errx(int status, const char* format, ...) {
    rest(true);
    va_list l;
    va_start(l, format);
    verrx(status, format, l);
}

int wtc_fuse_pthread_sigmask(int how, const sigset_t* set, sigset_t* old) {
    return wtc::rt::Fuse::masking([&] { return pthread_sigmask(how, set, old); });
}
int wtc_fuse_sigprocmask(int how, const sigset_t* set, sigset_t* old) {
    return wtc::rt::Fuse::masking([&] { return sigprocmask(how, set, old); });
}

pthread_t wtc_fuse_pthread_self() {
    auto* c = current();
    return c ? c->self() : pthread_self();
}
pid_t wtc_fuse_gettid() {
    const pid_t own = id();
    return own ? own : static_cast<pid_t>(syscall(SYS_gettid));
}
int wtc_fuse_sched_setaffinity(pid_t t, size_t n, const cpu_set_t* set) {
    return sched_setaffinity(t ? t : id(), n, set);
}
int wtc_fuse_sched_getaffinity(pid_t t, size_t n, cpu_set_t* set) {
    return sched_getaffinity(t ? t : id(), n, set);
}
// Where the consumer says that it has nothing to do.
int wtc_fuse_sched_yield() { return rest(false) ? 0 : sched_yield(); }
unsigned wtc_fuse_sleep(unsigned seconds) { return rest(true), sleep(seconds); }
int wtc_fuse_usleep(useconds_t us) { return rest(true), usleep(us); }
int wtc_fuse_nanosleep(const timespec* t, timespec* left) { return rest(true), nanosleep(t, left); }
int wtc_fuse_clock_nanosleep(clockid_t c, int flags, const timespec* t, timespec* left) {
    return rest(true), clock_nanosleep(c, flags, t, left);
}
// These wait for the outside too, but no longer than they are told; with no
// time given they only ask.
int wtc_fuse_poll(pollfd* f, nfds_t n, int ms) { return rest(ms != 0), poll(f, n, ms); }
int wtc_fuse_ppoll(pollfd* f, nfds_t n, const timespec* t, const sigset_t* s) {
    return rest(!t || t->tv_sec || t->tv_nsec), ppoll(f, n, t, s);
}
int wtc_fuse_select(int n, fd_set* r, fd_set* w, fd_set* e, timeval* t) {
    return rest(!t || t->tv_sec || t->tv_usec), select(n, r, w, e, t);
}
int wtc_fuse_pselect(int n, fd_set* r, fd_set* w, fd_set* e, const timespec* t, const sigset_t* s) {
    return rest(!t || t->tv_sec || t->tv_nsec), pselect(n, r, w, e, t, s);
}
int wtc_fuse_epoll_wait(int d, epoll_event* e, int n, int ms) { return rest(ms != 0), epoll_wait(d, e, n, ms); }
int wtc_fuse_epoll_pwait(int d, epoll_event* e, int n, int ms, const sigset_t* s) {
    return rest(ms != 0), epoll_pwait(d, e, n, ms, s);
}
// These wait for as long as nothing comes.
ssize_t wtc_fuse_read(int d, void* b, size_t n) { return beforeInput(d), read(d, b, n); }
ssize_t wtc_fuse_readv(int d, const iovec* v, int n) { return beforeInput(d), readv(d, v, n); }
ssize_t wtc_fuse_recv(int d, void* b, size_t n, int f) { return beforeInput(d), recv(d, b, n, f); }
ssize_t wtc_fuse_recvfrom(int d, void* b, size_t n, int f, sockaddr* a, socklen_t* l) { return beforeInput(d), recvfrom(d, b, n, f, a, l); }
ssize_t wtc_fuse_recvmsg(int d, msghdr* m, int f) { return beforeInput(d), recvmsg(d, m, f); }
int wtc_fuse_accept(int d, sockaddr* a, socklen_t* l) { return beforeInput(d), accept(d, a, l); }
int wtc_fuse_accept4(int d, sockaddr* a, socklen_t* l, int f) { return beforeInput(d), accept4(d, a, l, f); }
char* wtc_fuse_fgets(char* b, int n, FILE* f) { return beforeInput(), fgets(b, n, f); }
ssize_t wtc_fuse_getline(char** b, size_t* n, FILE* f) { return beforeInput(), getline(b, n, f); }
size_t wtc_fuse_fread(void* b, size_t s, size_t n, FILE* f) { return beforeInput(), fread(b, s, n, f); }
// What getline() is with optimisation, in glibc's headers.
ssize_t wtc_fuse_getdelim(char** b, size_t* n, int c, FILE* f) { return beforeInput(), getdelim(b, n, c, f); }
int wtc_fuse_fgetc(FILE* f) { return beforeInput(), fgetc(f); }
int wtc_fuse_getc(FILE* f) { return beforeInput(), getc(f); }
int wtc_fuse_getchar() { return beforeInput(), getchar(); }

int wtc_fuse_sched_getscheduler(pid_t t) { return sched_getscheduler(t ? t : id()); }
int wtc_fuse_sched_getparam(pid_t t, sched_param* p) { return sched_getparam(t ? t : id(), p); }

}  // extern "C"
