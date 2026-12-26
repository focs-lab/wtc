// wtc::rt::fuse: the consumer of one queue, a coroutine that the producer's
// thread enters after each push.
//
// What the compiler does (--wtc-fuse, docs/fuse.md): the consumer's
// std::thread is started as ever and spends its life in live(); pushed()
// follows every push; point() comes before everything the consumer does to
// the queue, and found() after it, with what it came to. The queue stays, and
// so does every other line of the consumer's: its loop, its locals, what it
// does when it finds nothing.
//
// The consumer's own thread begins the consumer and runs it until it has
// found nothing, done what it does then, and come back to look. From then on
// whoever pushes runs it, to the same point. Its own thread sleeps, and now
// and then sees whether anybody has been at it; where nobody has, or a push
// was missed, it runs it itself. So the consumer needs no push to go on: it
// sees a flag that stops it, does its idle work and ends, a little later than
// it would have. Its thread is there to be joined, pinned, named, and ends
// when it does.
//
// Whether an element is there the queue says itself: a pop that returns
// false, a null pointer, an empty optional; empty(); a size of nought. What
// says nothing (a counter read) is taken for a question: a consumer that goes
// on asking leaves after kAsks or kBrief. And after kMost points it leaves
// whatever the answers were, since they may mean something else, and a pop
// that throws gives none. To leave at a point is always safe: read wrongly,
// an answer costs time.
//
// One real thread at a time runs it (held_). A push made while another
// thread is at it is not missed: who lets go looks again (run). Both sides
// write, then read what the other wrote, so all four are seq_cst.
//
// What belongs to a thread and is changed by calls the program does not
// see is kept apart at each switch: errno, the exceptions being handled, the
// rounding modes, and how many locks are held. What the program itself names of
// its thread the compiler refuses, or asks here (self, id).
//
// Facts it rests on, and what breaks if one is false:
//   - one thread pushes, one pops (pushed_ has one writer);
//   - the consumer waits for nothing that the producer does after the push:
//     the producer would wait for itself. This is not known, so it is looked
//     after: in each round of a loop that may be such a wait the consumer asks
//     whether to go to its own thread (round), which wants it where it does not
//     come back (look). What waits in a library asks nothing, and is only told
//     of;
//   - every lock either side takes is counted (hold; shim/fuse.cpp). Its
//     producer enters it with none in its hands, so the consumer never waits
//     for one of its producer's; and with one in its own hands it leaves the
//     producer's thread for its own only, and its own for nobody. A lock that
//     knows its owner it takes on its own thread (go), a plain one anywhere: no
//     plain one of the C library's looks who lets it go;
//   - it names no thread-local variable: the compiler keeps the address of
//     one across the switch.

#pragma once

#if !defined(__x86_64__) || !defined(__linux__)
#error "wtc::rt::fuse switches stacks on x86-64 Linux only"
#endif

#include <atomic>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cxxabi.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <unwind.h>

#if defined(__SANITIZE_THREAD__)
#define WTC_FUSE_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define WTC_FUSE_TSAN 1
#endif
#endif
#ifdef WTC_FUSE_TSAN
// sanitizer/tsan_interface.h, which the pinned clang does not bring.
extern "C" {
void* __tsan_get_current_fiber();
void* __tsan_create_fiber(unsigned flags);
void __tsan_destroy_fiber(void* fiber);
void __tsan_switch_to_fiber(void* fiber, unsigned flags);
}
#endif

// Saves what a call must keep and the stack, takes up the other's.
extern "C" void wtc_fuse_switch(void** from, void* to);
__asm__(R"(
.pushsection .text
.weak wtc_fuse_switch
.type wtc_fuse_switch,@function
wtc_fuse_switch:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp
    stmxcsr (%rsp)
    fnstcw 4(%rsp)
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    ldmxcsr (%rsp)
    fldcw 4(%rsp)
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
.size wtc_fuse_switch,.-wtc_fuse_switch
.popsection
)");

namespace wtc::rt {

class Fuse {
public:
    using Body = void (*)(void*);

    // `anyWanted` may be kept where the consumers' code reads it for itself:
    // one of the program's is to go to its own thread.
    constexpr Fuse() : anyWanted_(wanted_) {}
    explicit constexpr Fuse(std::atomic<int>& anyWanted) : anyWanted_(anyWanted) {}

    // On the consumer's own thread: runs body(arg), here and wherever it is
    // entered, and returns when it has ended.
    void live(Body body, void* arg) {
        body_ = body;
        arg_ = arg;
        real_ = pthread_self();
        tid_ = static_cast<pid_t>(syscall(SYS_gettid));
        stack_ = static_cast<char*>(mmap(nullptr, kStack + kGuard, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK | MAP_NORESERVE, -1, 0));
        if (stack_ == MAP_FAILED || mprotect(stack_, kGuard, PROT_NONE)) {
            std::perror("wtc: no stack for a fused consumer");
            std::abort();
        }
        // The modes a thread begins with are its creator's, and this one has
        // them.
        std::uint32_t sse;
        std::uint16_t x87;
        __asm__ volatile("stmxcsr %0\n\tfnstcw %1" : "=m"(sse), "=m"(x87));
        void** top = reinterpret_cast<void**>(stack_ + kGuard + kStack);
        *--top = nullptr;  // entry() begins as if called
        *--top = reinterpret_cast<void*>(&Fuse::entry);
        for (int i = 0; i < 6; ++i) *--top = nullptr;
        *--top = reinterpret_cast<void*>(std::uint64_t{x87} << 32 | sse);
        own_ = top;
#ifdef WTC_FUSE_TSAN
        fiber_ = __tsan_create_fiber(0);
#endif
        // It begins here, so that what it does before it comes to the queue is
        // done on its own thread whatever the producer pushes meanwhile.
        held_.store(kHere, std::memory_order_relaxed);
        sigset_t held;
        pthread_sigmask(SIG_BLOCK, nullptr, &held);
        for (int s = 1; s <= SIGRTMAX; ++s)
            if (s != SIGKILL && s != SIGSTOP && sigismember(&held, s) == 1) signals_ |= std::uint64_t{1} << (s - 1);
        started_.store(true, std::memory_order_release);
        visit(true);

        long rest = kRestLeast, away = 0;
        bool left = false;
        for (std::uint64_t entries = 0; !over_.load(std::memory_order_acquire);) {
            // A bell that rings from here on is not slept through.
            const int bell = bell_.load(std::memory_order_seq_cst);
            if (!resting_.load(std::memory_order_seq_cst) && !apart_.load(std::memory_order_seq_cst) && !over_.load(std::memory_order_seq_cst))
                sleep(rest, bell);
            if (over_.load(std::memory_order_acquire)) break;
            if (kElastic && !apart_.load(std::memory_order_relaxed) && tooMuch()) {
                partNow();
                // From now on nobody else runs it: at once.
                for (int i = 0; held_.load(std::memory_order_acquire) && i < 100'000; ++i) __builtin_ia32_pause();
                rest = kRestLeast;
            }
            if (held_.load(std::memory_order_acquire)) {
                look();
                continue;
            }
            const std::uint64_t now = entries_.load(std::memory_order_relaxed);
            const bool lying = pushed_.load(std::memory_order_seq_cst) != seen_.load(std::memory_order_seq_cst);
            // Now and then though the producer enters it all the time: it may
            // have work of its own for when there is nothing.
            away += rest;
            if (now == entries || lying || away > kAway || resting_.load(std::memory_order_acquire)) left = visit(), away = 0;
            // One that has just left may hold what its producer waits for.
            rest = lying || left ? kRestLeast : rest * 2 < kRestMost ? rest * 2 : kRestMost;
            entries = entries_.load(std::memory_order_relaxed);
        }
        // Whoever ran it last has let go of its stack.
        while (held_.load(std::memory_order_acquire)) sched_yield();
        munmap(stack_, kStack + kGuard);
#ifdef WTC_FUSE_TSAN
        __tsan_destroy_fiber(fiber_);
#endif
    }

    // The producer, after each push.
    // `within` says whether the producer is a consumer too, whose own work is
    // then in the time it has to itself.
    void pushed(bool (*within)() = nullptr) {
        // Apart it looks for itself, and needs no fence here.
        if (apart_.load(std::memory_order_relaxed)) {
            pushed_.store(pushed_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
            return;
        }
        pushed_.store(pushed_.load(std::memory_order_relaxed) + 1, std::memory_order_seq_cst);
        // The consumer may wait for that lock, and gets the element on its own
        // thread. A producer that always pushes so is better off without it.
        if (locks()) {
            if (locked_.third()) part();
            else if (!held_.load(std::memory_order_seq_cst)) wake(1);
            return;
        }
        if (started_.load(std::memory_order_acquire) && !resting_.load(std::memory_order_relaxed) &&
            !apart_.load(std::memory_order_relaxed)) {
            // A signal it holds back would find it at work here.
            if (signals_ && !holdsBack(signals_)) {
                if (open_.third()) part();
                else if (!held_.load(std::memory_order_seq_cst)) wake(1);
                return;
            }
            by_.store(thisThread(), std::memory_order_relaxed);
            if (kElastic) runTimed(within);
            else run(false);
        }
    }

    // Before the consumer takes from the queue (`pop`) or looks at it. Other
    // threads may run the same code, and the consumer may do the same to
    // another queue of the class: that is nothing here. Until it has tried to
    // take something, which queue is its is not known.
    void point(bool pop, const void* queue) {
        if (!inside()) return;
        if (pop) queue_ = queue;
        else if (queue_ != queue) return;
        // Come to another queue it has not come back to this one.
        beats_.store(beats_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        if (guarded_) return;
        if (alone_.load(std::memory_order_relaxed) && !visiting_) {
            goOwn();
            return;
        }
        // Its producer may want that lock: from now on it is on its own thread.
        if (locks()) {
            strikes_.n = 3;
            apart_.store(true, std::memory_order_relaxed);
            if (!visiting_) goOwn();
            return;
        }
        if (apart_.load(std::memory_order_relaxed)) {
            asked_at_ = 0;  // that was asked elsewhere
            if (kElastic) pointApart();
            return;
        }
        // Its own thread is at it, and the producer pushes: that one's turn,
        // but not where it has slept in its work, before it has caught up. The
        // first few it takes all the same, for a push that came alone would
        // wait for the next; then it leaves.
        if (idle_) kept_ = false;
        if (visiting_ && !kept_) {
            const std::uint64_t now = pushed_.load(std::memory_order_seq_cst);
            if (now - arrived_ > kFew) yielded_ = true;
            else if (now != arrived_ && idle_ && looked_ == now) leaves_ = true;
        }
        if (yielded_ || leaves_ || (!visiting_ && idle_ && (pop || !popped_ || asides_)) || asked_ >= kAsks || ++points_ > kMost ||
            ((idle_ || asked_) && since(visiting_ ? kVisit : kBrief))) {
            // A pop that tries for long before it says that there is nothing:
            // each push would pay for that. Two threads are better then.
            if (drags_ >= kDragsMost && !visiting_) {
                apart_.store(true, std::memory_order_relaxed);
                resting_.store(true, std::memory_order_relaxed);
                yielded_ = true;
            }
            handBack(looked_);
        }
        looked_ = pushed_.load(std::memory_order_seq_cst);
        // How long a question takes is measured now and then. A push has two
        // as a rule, so that is not each time the same one.
        asked_at_ = 0;
        if (++turn_ == 7) {
            turn_ = 0;
            if (!visiting_) asked_at_ = __builtin_ia32_rdtsc();
        }
    }

    // Before the consumer yields, or sleeps (`longer`): it says that it has
    // nothing to do, or waits for something that need not be a push. On the
    // producer's thread it hands back instead, and it is its own that sleeps.
    // A yield in the midst of its work, having found something, is let go;
    // one that comes again and again is a wait, and its own thread's too.
    // Returns whether it has yielded.
    bool rest(bool longer) {
        if (!inside() || visiting_ || guarded_) return false;
        if (locks()) return go();  // its producer may want that one
        beats_.store(beats_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        if (!longer && !idle_) {
            if (!since(kBrief)) return true;
            longer = true;
        }
        if (longer) {
            if (inHandler()) return false;
            resting_.store(true, std::memory_order_relaxed);
            yielded_ = true;
        }
        // Having looked and found nothing, it would know of a push since.
        handBack(idle_ ? looked_ : pushed_.load(std::memory_order_seq_cst));
        return true;
    }

    // Before a call that waits for what comes from outside, which may be what
    // its producer sends after the push. `waits` where nothing has come, or
    // that is not known: then, having found an element, it goes on.
    void beforeInput(bool waits) {
        if (waits && inside() && !visiting_) rest(true);
    }

    // What that came to.
    // An element that is looked at and stays is no progress yet.
    enum Found : int { kNothing = 0, kSomething = 1, kUnsaid = 2, kStays = 3 };
    void found(bool pop, const void* queue, int what) {
        if (!inside() || queue_ != queue) return;
        if (what == kNothing) {
            idle_ = true;
            // One look more, how many there are say, belongs to that: it has
            // work of its own after it perhaps, and is through with its round
            // only when it takes again. Not where it calls code that is not
            // read, and may wait in there.
            if (pop) popped_ = !stays_, asides_ = 0;
            else ++asides_;
            if (asked_at_) drags_ = __builtin_ia32_rdtsc() - asked_at_ > kDrags ? drags_ + 1 : 0;
            return;
        }
        if (pop && what != kStays) took_ = true;
        if (what == kStays) idle_ = false;
        if (what == kSomething) {
            if (timed_ && visiting_) timed_ = false, busyAt_ = __builtin_ia32_rdtsc();
            idle_ = popped_ = false, asides_ = 0;
            asked_ = 0;
            since_ = 0;
        } else if (!visiting_) {
            ++asked_;
        } else {
            asked_ = 1;
        }
    }

    // Around code that may be in the midst of something of its thread's.
    void guard(int by) {
        if (inside()) guarded_.store(guarded_.load(std::memory_order_relaxed) + by, std::memory_order_relaxed);
    }

    // Whoever runs here takes a lock, or lets go of one. Out of line: the
    // thread may be another than a moment ago, and its variable elsewhere. One
    // let go of that another took counts for nothing.
    static __attribute__((noinline)) void hold(int by) {
        __asm__ volatile("" : : : "memory");
        int& n = locks();
        n = n + by > 0 ? n + by : 0;
    }

    // Before the consumer does what only its own thread may, or what may wait
    // for its producer. `again` counts it: the third time in a row it stays
    // there for good. Whether it went. Not in the midst of a signal's handler
    // that runs the same code: what it interrupted is that thread's.
    bool go(bool again = true) {
        if (!inside() || guarded_ || visiting_) return false;
        if (inHandler()) {
            // Asked again in a millisecond, not in the handler's every round.
            unwant();
            return false;
        }
        if (again && strikes_.third()) apart_ = true;
        goOwn();
        return true;
    }

    // From now on, started or not, it runs on its own thread only: a signal is
    // about to be sent to one thread, or may be from now on. Returns when it
    // has left its producer's, for its handler may wait for what the consumer
    // is in the midst of. That may take as long as its work does: from a wait it
    // comes away. Only one that cannot, or that the caller has interrupted, is
    // let be after a second, for it may wait for whoever calls this.
    void alone() {
        alone_.store(true, std::memory_order_seq_cst);
        part();
        const long from = nanoseconds(CLOCK_MONOTONIC);
        bool asked = false;
        while (held_.load(std::memory_order_seq_cst) == kThere && !inside()) {
            const bool cannot = stays_ || guarded_.load(std::memory_order_relaxed) || by_.load(std::memory_order_relaxed) == thisThread();
            if (cannot && nanoseconds(CLOCK_MONOTONIC) - from > 1'000'000'000) break;
            if (!stays_) {
                asked = true;
                wanted_.store(1, std::memory_order_relaxed);
                anyWanted_.store(1, std::memory_order_relaxed);
            }
            const timespec t{0, 20'000};
            nanosleep(&t, nullptr);
        }
        if (asked) unwant();
    }

    // Before it starts: it is never to be asked to change threads, for it
    // calls code that is not known not to mind.
    void stay() { stays_ = true; }

    // In each round of a loop that may be a wait, and after a lock is let go.
    void round() {
        if (wanted_.load(std::memory_order_relaxed)) go();
    }

    // As a function begins that may be a wait by calling itself. If that takes
    // stack, there is more of it to take in the time until the consumer is
    // wanted than there is stack. So half is for its producer's thread. The
    // other half is its own thread's: as written it had no more than one half,
    // so what goes on past that is a wait that has become longer. It sleeps at
    // each step then, for its producer may be waiting for this processor.
    void deep() {
        if (!inside()) return;
        const long left = static_cast<const char*>(__builtin_frame_address(0)) - (stack_ + kGuard);
        if (left >= static_cast<long>(kThread)) return;
        go();
        if (!visiting_) return;
        const int error = errno;
        const timespec t{0, left < static_cast<long>(kThread / 2) ? 1'000'000 : 50'000};
        nanosleep(&t, nullptr);
        errno = error;
    }

    // Whether it would come away in a round, so that it is to wait in rounds
    // and not in the kernel.
    bool movable() const { return inside() && !visiting_ && !stays_ && !guarded_; }

    // In the child of a fork, where the consumer's thread is not.
    void forked() {
        started_.store(false, std::memory_order_relaxed);
        child_ = true;
    }

    // Whether the caller runs on the coroutine's stack.
    bool inside() const {
        return started_.load(std::memory_order_acquire) && !over_.load(std::memory_order_relaxed) && onStack();
    }
    bool onStack() const {
        const char* here = static_cast<const char*>(__builtin_frame_address(0));
        return stack_ && here >= stack_ && here < stack_ + kGuard + kStack;
    }
    // In a child that the consumer forks it is still the one that forked.
    bool runs() const { return inside() || (child_ && onStack()); }
    pthread_t self() const { return runs() ? real_ : pthread_self(); }
    // For a call to which 0 is the thread it is made on.
    pid_t id() const { return inside() ? tid_ : 0; }

private:
    static constexpr std::size_t kThread = std::size_t{8} << 20;  // a thread's default
    static constexpr std::size_t kStack = 2 * kThread;             // touched pages only; see deep()
    static constexpr std::size_t kGuard = 4096;
    // How long it stays, in points, in questions with no answer, and in
    // ticks of the time-stamp counter once it finds nothing: microseconds on
    // the producer's thread, a tenth of a millisecond on its own.
    static constexpr unsigned kMost = 4096, kAsks = 64;
    static constexpr std::uint64_t kBrief = 20'000, kVisit = 300'000, kDrags = 300'000;
    static constexpr std::uint64_t kFew = 16;  // pushes
    static constexpr unsigned kDragsMost = 4;  // measured in a row
    static constexpr long kRestLeast = 50'000, kRestMost = 1'000'000, kAway = 2'000'000;  // nanoseconds

    // Until it ends, or for so long.
    void sleep(long nanoseconds, int bell) {
        const timespec t{0, nanoseconds};
        static_assert(sizeof(bell_) == sizeof(int));
        syscall(SYS_futex, &bell_, FUTEX_WAIT_PRIVATE, bell, &t, nullptr, 0);
    }

    // Another that is wanted still is asked for again in a millisecond.
    void unwant() {
        wanted_.store(0, std::memory_order_relaxed);
        anyWanted_.store(0, std::memory_order_relaxed);
    }

    void handBack(std::uint64_t known) {
        unwant();
        seen_.store(known, std::memory_order_seq_cst);
        leave();
        idle_ = popped_ = false, asides_ = 0;
        asked_ = points_ = 0;
        since_ = 0;
    }

    // A consumer that stays on its producer's thread and does not come back
    // to the queue may be waiting for what its producer does next, and would
    // for ever. Its own thread sees that and asks for it; it is given up in
    // the next round of a loop that may be such a wait (round()), or when it
    // lets go of a lock. On its own thread it is what it would be without all
    // this. The third time in a row it stays there for good.
    static constexpr long kTooLong = 2'000'000;  // of the producer's processor time
    static constexpr long kMuchTooLong = 100'000'000;  // of anybody's: it may nap in there
    static constexpr long kSayAfter = 1'000'000'000;
    static constexpr long kInARow = 1'000'000'000;
    struct Strikes {
        int n = 0;
        long last = 0;
        bool third() {
            const long now = nanoseconds(CLOCK_MONOTONIC);
            n = now - last < kInARow ? n + 1 : 1;
            last = now;
            return n >= 3;
        }
    };

    static long nanoseconds(clockid_t c) {
        timespec t{};
        clock_gettime(c, &t);
        return t.tv_sec * 1'000'000'000 + t.tv_nsec;
    }

    // On its own thread, while another runs the consumer.
    void look() {
        if (resting_.load(std::memory_order_relaxed)) return;
        const std::uint64_t beats = beats_.load(std::memory_order_relaxed), entries = entries_.load(std::memory_order_relaxed);
        const pid_t by = by_.load(std::memory_order_relaxed);
        const clockid_t clock = static_cast<clockid_t>(~static_cast<unsigned>(by) << 3 | 6);  // of that thread
        const long now = nanoseconds(CLOCK_MONOTONIC), spent = nanoseconds(clock);
        if (beats != lastBeats_ || entries != lastEntries_ || !lookedAt_) {
            lastBeats_ = beats, lastEntries_ = entries;
            lookedAt_ = now, spent_ = spent;
            return;
        }
        if (!stays_ && (spent - spent_ > kTooLong || now - lookedAt_ > kMuchTooLong)) {
            wanted_.store(1, std::memory_order_relaxed);
            anyWanted_.store(1, std::memory_order_relaxed);
        }
        if (now - lookedAt_ > kSayAfter && !said_) {
            said_ = true;
            static const char what[] =
                "wtc: a fused consumer has not come back to its queue for a second; does it wait for its producer? (docs/fuse.md)\n";
            if (write(2, what, sizeof what - 1) < 0) {}
            if (std::getenv("WTC_FUSE_ABORT")) std::abort();
        }
    }

    static pid_t thisThread() {
        static thread_local const pid_t tid = static_cast<pid_t>(syscall(SYS_gettid));
        return tid;
    }

    // Whether a signal's handler is at work here: the frame that the kernel
    // made for it is on the stack then. The signals held back do not say, for
    // the program may change them in more ways than are seen.
    static bool inHandler() {
        bool in = false;
        _Unwind_Backtrace(
            [](_Unwind_Context* at, void* in) {
                int interrupted = 0;
                _Unwind_GetIPInfo(at, &interrupted);
                if (!interrupted) return _URC_NO_REASON;
                *static_cast<bool*>(in) = true;
                return _URC_END_OF_STACK;
            },
            &in);
        return in;
    }

    // Whether this thread holds back all of these signals. Asked at each push:
    // the program may change them in more ways than are seen.
    static bool holdsBack(std::uint64_t signals) {
        std::uint64_t now = 0;
        syscall(SYS_rt_sigprocmask, SIG_BLOCK, nullptr, &now, sizeof now);
        return !(signals & ~now);
    }

    // Its own thread is to run it next.
    void goOwn() {
        resting_.store(true, std::memory_order_relaxed);
        yielded_ = true;
        handBack(pushed_.load(std::memory_order_seq_cst));
    }
    // As many cores as the load needs (--fuse-elastic). A consumer that takes
    // much of its producer's time is better off on its own thread, and there
    // its producer is; one that is seldom busy is not. Which it is changes, so
    // both are measured: the producer times one push in four and parts from it
    // at once, for a queue may be growing outside; the consumer's own thread
    // asks every millisecond, for one that does not come out at all; and
    // apart it times one element in sixteen, and joins its producer again
    // when it has been calm for most of a tenth of a second, or has not got a
    // processor of its own there.
#ifdef WTC_FUSE_ELASTIC
    static constexpr bool kElastic = true;
#else
    static constexpr bool kElastic = false;
#endif
    static constexpr std::uint64_t kWindow = 3'000'000;  // ticks
    static constexpr std::uint64_t kOver = 30'000;       // ticks, some 12 us
    static constexpr unsigned kInDebt = 3, kCalm = 100, kOnce = 8;  // times
    static constexpr long kLost = 3'000'000;             // nanoseconds
    static constexpr std::uint64_t kAgainLeast = 60'000'000, kAgainMost = 6'000'000'000;  // ticks: some 20 ms to 2 s

    // The producer enters it.
    void runTimed(bool (*within)()) {
        if (pushTurn_++ & 3) {
            run(false);
            return;
        }
        const std::uint64_t from = __builtin_ia32_rdtsc();
        run(false);
        // Four pushes, of which this one stands for all. How far the consumer
        // is over its share of that time is added up, and a pause of the
        // producer's pays it off: a burst is not work for two. A source of
        // events may have been waiting in the time it had to itself, so more
        // is asked of it than of a consumer.
        const std::uint64_t in = 4 * (__builtin_ia32_rdtsc() - from), all = from - timedAt_;
        const bool first = !timedAt_, stage = within && within();
        timedAt_ = from;
        stage_.store(stage, std::memory_order_relaxed);
        const std::uint64_t share = all / 10 * (stage ? 4 : 6);
        debt_ = first || debt_ + in < share ? 0 : debt_ + in - share;
        // One element may cost more than that, so it is to last as well.
        inDebt_ = debt_ ? inDebt_ + 1 : 0;
        if (debt_ < kOver || inDebt_ < kInDebt || apart_.load(std::memory_order_relaxed) || !worthATry()) return;
        debt_ = inDebt_ = 0;
        part();
    }
    // The producer has its consumer go apart.
    void part() {
        parted_.store(true, std::memory_order_relaxed);
        apart_.store(true, std::memory_order_seq_cst);
        wake(1);
    }
    // Its own thread asks, while another runs the consumer.
    bool tooMuch() {
        const std::uint64_t now = __builtin_ia32_rdtsc();
        if (now - windowAt_ <= kWindow) return false;
        const std::uint64_t inside = insideFor_.load(std::memory_order_relaxed), entries = entries_.load(std::memory_order_relaxed);
        // One that does not come out is not counted yet.
        const bool stuck = entries == entriesThen_ && held_.load(std::memory_order_acquire);
        const bool much = stuck || inside - insideThen_ > (now - windowAt_) / 10 * (stage_.load(std::memory_order_relaxed) ? 5 : 7);
        const bool first = !windowAt_;
        windowAt_ = now, insideThen_ = inside, entriesThen_ = entries;
        // One entry in eight is timed: where they are rare one of them says
        // little.
        much_ = much && !first ? much_ + 1 : 0;
        if (much_ < 3 || !worthATry()) return false;
        much_ = 0;
        return true;
    }
    void partNow() {
        countCalm();
        apart_.store(true, std::memory_order_seq_cst);
    }
    void countCalm() {
        calm_ = windows_ = 0, lost_ = 0, busy_ = busyAt_ = 0, busyOfLate_ = 512, calmAt_ = __builtin_ia32_rdtsc();
        real_ns_ = nanoseconds(CLOCK_MONOTONIC), own_ns_ = nanoseconds(CLOCK_THREAD_CPUTIME_ID);
    }
    // Where there are more threads than processors another one that polls only
    // takes time from the rest. The last time it was so; it is tried again,
    // later each time.
    bool worthATry() const { return __builtin_ia32_rdtsc() >= notBefore_.load(std::memory_order_relaxed); }
    // It polls without pause, so what it did not have of the time since the
    // last window others had. A few milliseconds of late are too many.
    bool starved() {
        const long real = nanoseconds(CLOCK_MONOTONIC), own = nanoseconds(CLOCK_THREAD_CPUTIME_ID);
        const long lost = real - real_ns_ - (own - own_ns_);
        real_ns_ = real, own_ns_ = own;
        lost_ += lost - lost_ / 16;
        if (++windows_ == kCalm) again_ = kAgainLeast;
        return lost_ > kLost;
    }
    void join() {
        apart_.store(false, std::memory_order_seq_cst);
        windowAt_ = 0;
        handBack(looked_);
    }
    // The consumer comes to its queue, apart.
    void pointApart() {
        if (!visiting_) {  // that was decided just now, and it is still here
            yielded_ = true, handBack(looked_);
            return;
        }
        if (strikes_.n >= 3 || drags_ >= kDragsMost || alone_.load(std::memory_order_relaxed)) return;  // for good
        if (parted_.load(std::memory_order_relaxed)) parted_.store(false, std::memory_order_relaxed), countCalm();
        timed_ = (++apartTurn_ & 15) == 0;
        if ((apartTurn_ & 15) != 1) return;
        const std::uint64_t now = __builtin_ia32_rdtsc();
        if (busyAt_) busy_ += 16 * (now - busyAt_), busyAt_ = 0;
        if (now - calmAt_ < kWindow) return;
        // Of late, not only since the last time: where elements are rare one
        // that is timed stands for sixteen. And where threads wait for a
        // processor one now and then seems to take long that does not.
        busyOfLate_ += (static_cast<std::int64_t>(1024 * busy_ / (now - calmAt_)) - busyOfLate_) / 8;
        calm_ = busyOfLate_ < 256 ? calm_ + 1 : calm_ > kOnce ? calm_ - kOnce : 0;
        calmAt_ = now, busy_ = 0;
        if (starved()) {
            notBefore_.store(now + again_, std::memory_order_relaxed);
            again_ = again_ * 4 < kAgainMost ? again_ * 4 : kAgainMost;
            join();
        } else if (calm_ >= kCalm && idle_) {
            join();
        }
    }

    void wake(int n) {
        bell_.fetch_add(1, std::memory_order_seq_cst);
        syscall(SYS_futex, &bell_, FUTEX_WAKE_PRIVATE, n, nullptr, nullptr, 0);
    }

    // Whether it has found nothing for so long.
    bool since(std::uint64_t ticks) {
        const std::uint64_t now = __builtin_ia32_rdtsc();
        if (!since_) since_ = now;
        return now - since_ > ticks;
    }

    // Its own thread's turn, for as long as there is something to take. A
    // producer that pushes meanwhile is given the time to take over; else a
    // stream of pushes would keep the consumer here, on another core than its
    // elements.
    // Returns whether it left as soon as it had caught up.
    bool visit(bool holding = false) {
        for (;; holding = false) {
            const Left left = run(true, holding);
            if (left == kLeft) return true;
            if (left == kDone || over_.load(std::memory_order_acquire)) return false;
            if (left == kTook) continue;
            const std::uint64_t entries = entries_.load(std::memory_order_relaxed);
            for (int i = 0; i < 1000 && entries_.load(std::memory_order_relaxed) == entries; ++i) __builtin_ia32_pause();
            if (entries_.load(std::memory_order_relaxed) != entries) return false;
        }
    }

    // How it left: having caught up with a push or two; or for the producer's
    // sake; or after taking something, with more perhaps; or none of these, or
    // another thread is at it.
    enum Left { kDone, kTook, kYielded, kLeft };
    Left run(bool visiting, bool holding = false) {
        Left left = kDone;
        do {
            int nobody = 0;
            if (!holding && !held_.compare_exchange_strong(nobody, visiting ? kHere : kThere, std::memory_order_seq_cst)) return kDone;
            holding = false;
            // Either this is seen, or alone() sees who holds it, and waits.
            if (!visiting && alone_.load(std::memory_order_seq_cst)) {
                held_.store(0, std::memory_order_seq_cst);
                return kDone;
            }
            if (!over_.load(std::memory_order_relaxed)) {
                visiting_ = visiting;
                if (visiting && resting_.load(std::memory_order_relaxed)) {
                    resting_.store(false, std::memory_order_relaxed);
                    kept_ = true;
                }
                yielded_ = took_ = leaves_ = false;
                arrived_ = pushed_.load(std::memory_order_seq_cst);
                const std::uint64_t n = entries_.load(std::memory_order_relaxed);
                const std::uint64_t from = kElastic && !visiting && (n & 7) == 0 ? __builtin_ia32_rdtsc() : 0;
                enter();
                if (from) insideFor_.store(insideFor_.load(std::memory_order_relaxed) + 8 * (__builtin_ia32_rdtsc() - from), std::memory_order_relaxed);
                entries_.store(n + 1, std::memory_order_relaxed);
                left = yielded_ ? kYielded : leaves_ ? kLeft : took_ ? kTook : kDone;
            }
            held_.store(0, std::memory_order_seq_cst);
            if (!visiting && resting_.load(std::memory_order_relaxed)) wake(1);
        } while (left != kYielded && !over_.load(std::memory_order_acquire) &&
                 pushed_.load(std::memory_order_seq_cst) != seen_.load(std::memory_order_seq_cst));
        return left;
    }

    // The C++ runtime's list of the exceptions a thread is handling.
    struct Exceptions {
        void* caught = nullptr;
        unsigned uncaught = 0;
    };

    // Kept out of line: each has an address of its own to come back to.
    __attribute__((noinline)) void enter() {
        entering() = this;
        const int error = errno;
        auto* e = reinterpret_cast<Exceptions*>(abi::__cxa_get_globals());
        const Exceptions callers = *e;
        const int callersLocks = locks();
        locks() = locks_;
        *e = exceptions_;
#ifdef WTC_FUSE_TSAN
        caller_ = __tsan_get_current_fiber();
        __tsan_switch_to_fiber(fiber_, 0);  // one thread: what it did before is before
#endif
        errno = error_;
        wtc_fuse_switch(&callers_, own_);
        error_ = errno;
        exceptions_ = *e;
        *e = callers;
        locks_ = locks();
        locks() = callersLocks;
        errno = error;
    }
    __attribute__((noinline)) void leave() {
#ifdef WTC_FUSE_TSAN
        __tsan_switch_to_fiber(caller_, 0);
#endif
        wtc_fuse_switch(&own_, callers_);
    }
    // Of whoever runs on this thread: the consumer's own are in locks_ while it
    // does not.
    static int& locks() {
        static thread_local int n = 0;
        return n;
    }
    // Read once, by entry(), on the thread that wrote it.
    static Fuse*& entering() {
        static thread_local Fuse* f = nullptr;
        return f;
    }
    // An exception that leaves the consumer ends the program, as it does
    // when it leaves a thread.
    static void entry() noexcept {
        Fuse* f = entering();
        f->body_(f->arg_);
        // The child of a fork the consumer made: its one thread has ended.
        if (f->child_) std::exit(0);
        f->over_.store(1, std::memory_order_release);
        f->wake(INT_MAX);
        f->leave();
        std::abort();
    }

    Body body_ = nullptr;
    void* arg_ = nullptr;
    pthread_t real_{};
    pid_t tid_ = 0;
    char* stack_ = nullptr;
    void *own_ = nullptr, *callers_ = nullptr;  // both sides' stacks, by whoever holds it
    Exceptions exceptions_;                     // the consumer's, while it is not running
    const void* queue_ = nullptr;
    int error_ = 0;
    std::uint64_t looked_ = 0;         // pushes when it last looked
    std::uint64_t arrived_ = 0;        // pushes when it was entered
    std::uint64_t since_ = 0;          // when it first found nothing
    unsigned points_ = 0, asked_ = 0;  // since it was entered; questions since it last found something
    bool idle_ = false;                // it found nothing last
    bool popped_ = false;              // and that was a pop's answer
    unsigned asides_ = 0;              // looks since, that found nothing either
    bool visiting_ = false;            // on its own thread
    unsigned drags_ = 0, turn_ = 0;  // questions that took long and found nothing, in a row
    std::uint64_t asked_at_ = 0;
    std::atomic<std::uint64_t> insideFor_{0};  // ticks the consumer had of its producer's time
    std::uint64_t windowAt_ = 0, insideThen_ = 0, entriesThen_ = 0;  // when its own thread last asked, and then
    std::uint64_t calmAt_ = 0, busy_ = 0, busyAt_ = 0;               // the same, apart
    std::int64_t busyOfLate_ = 0;  // of 1024
    unsigned much_ = 0, calm_ = 0, apartTurn_ = 0, windows_ = 0;
    long real_ns_ = 0, own_ns_ = 0, lost_ = 0;
    std::uint64_t again_ = kAgainLeast;           // how long not to part once it has found no processor
    std::atomic<std::uint64_t> notBefore_{0};
    bool timed_ = false;
    std::atomic<bool> parted_{false};    // by the producer, and its own thread is to count from now
    std::atomic<bool> stage_{false};     // its producer is a consumer too
    unsigned pushTurn_ = 0;              // the producer's
    unsigned inDebt_ = 0;
    std::uint64_t timedAt_ = 0, debt_ = 0;
    Strikes strikes_;                  // times it was taken away, in a row
    Strikes locked_;                   // pushes with a lock held; the producer's
    Strikes open_;                     // pushes with one of signals_ let in; the producer's
    std::uint64_t signals_ = 0;        // what its own thread holds back; before it starts
    int locks_ = 0;    // it holds, while it is not running
    std::atomic<int> guarded_{0};  // it is in code that it is not to be taken from
    bool said_ = false, stays_ = false;
    std::uint64_t lastBeats_ = 0, lastEntries_ = 0;  // what its own thread saw last
    long lookedAt_ = 0, spent_ = 0;
    std::atomic<std::uint64_t> beats_{0};  // times it came to its queue, or yielded
    std::atomic<int> wanted_{0};           // it is to go to its own thread
    std::atomic<int>& anyWanted_;
    std::atomic<pid_t> by_{0};
    bool kept_ = false;                // there since it yielded or slept in its work
    bool yielded_ = false, took_ = false, leaves_ = false, child_ = false;
#ifdef WTC_FUSE_TSAN
    void *fiber_ = nullptr, *caller_ = nullptr;
#endif
    std::atomic<bool> started_{false};
    std::atomic<int> over_{0};
    std::atomic<int> bell_{0};  // rung to wake its own thread
    enum Held : int { kHere = 1, kThere = 2 };  // by its own thread, by another
    alignas(64) std::atomic<int> held_{0};
    std::atomic<bool> alone_{false};
    // It stays on its own thread. Read at each push, so not beside what the
    // consumer writes there.
    std::atomic<bool> apart_{false};
    std::atomic<bool> resting_{false};       // it sleeps next, on its own thread
    std::atomic<std::uint64_t> seen_{0};     // pushes known of when it last left
    std::atomic<std::uint64_t> entries_{0};  // written by whoever holds it
    alignas(64) std::atomic<std::uint64_t> pushed_{0};
};

}  // namespace wtc::rt
