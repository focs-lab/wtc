#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#include "topology.hpp"
#include "../runtime/segment_queue.hpp"
#include "../runtime/spmc_queue.hpp"
#include "../runtime/spsc_ring.hpp"
#include "../runtime/waiter.hpp"

#ifndef WTC_BATCH_K
#define WTC_BATCH_K 64
#endif

namespace wtc {

// Whether no push of a T copies it, though the type says it can be copied: a
// struct with a vector of unique_ptr says so and does not compile when it
// is. The functions kept for the compiler, called or not, then do not copy
// either. wtc-cc specialises it for such an element of a queue it lifts,
// whose class only moves (tools/wtc-cc, --lift).
template <class T>
struct never_copied : std::false_type {};

// How pop_wait waits: spinning, sleeping in the kernel, or spinning for a
// while and then sleeping (runtime/waiter.hpp). Chosen when the queue is
// built.
using wait_policy = rt::wait_policy;

// A queue with one API and several implementations, chosen per object at
// construction by a topology tag. The general-purpose one is a list of array
// segments whose cells producers and consumers take with one fetch-and-add
// each (runtime/segment_queue.hpp), and the one for many producers and one
// consumer (mpsc) the same queue with its consumer's side unshared; the
// single-producer single-consumer one is a wait-free ring from runtime/,
// and the one for one producer and many consumers (spmc) a list of segments
// the producer fills alone and the consumers claim cells of with a
// compare-and-swap (runtime/spmc_queue.hpp). The tag is the whole substitution
// mechanism: the compiler rewrites the constant at one constructor call and
// every operation on that object follows it through one predictable branch,
// or, where the compiler knows the tag of the one queue an operation acts
// on, calls that implementation's own entry point (push_ring and the
// others below) in place of it.
//
// Every implementation holds the elements themselves in its cells: a push
// copies or moves its argument into the cell, and nothing is allocated per
// element on the producer's side. What a pop does with the element is the
// element's ownership, and there are three kinds:
//
//   - Transfer: try_pop(T&) moves the element out of the cell into the
//     consumer's object. No allocation on either side.
//   - Share: try_pop() returns a shared_ptr<T>, the original API, and
//     allocates the element it returns, on the consumer's side, from the
//     cell. The memory that crosses the threads is the cell's, which the
//     queue owns and reuses; the allocation and the free are on the same
//     thread. That is the form every program written against the original
//     queue uses, and it is what the compiler sees unless it proves more.
//   - Borrow: with the spsc_inline tag, try_pop() hands the element out in
//     place through a shared_ptr that owns nothing (the aliasing constructor
//     over an empty owner). That pointer is valid until the consumer's next
//     try_pop, which is the contract the compiler proves before choosing
//     the tag; the element is destroyed in place then, so only a trivially
//     destructible type may be lent. The queue may be destroyed meanwhile,
//     but by another thread: the element's block then stays for the thread
//     that has it. Where many such blocks are kept, a new queue runs as spsc
//     (runtime/readers.hpp). With WTC_CHECK the pointer shares a
//     per-queue guard instead, and a try_pop that finds it still referenced
//     aborts.
//
// A pop runs the element's move (and, for try_pop(T&), the destructor of
// the object it moves into) while the queue still holds the cell, so the
// element type's move, copy and destructor may push to a wtc::queue but
// must not pop from one (runtime/hazard.hpp, kPopSlot); a push runs them
// too, and pushes may nest so up to four deep inside one push, one inside
// another, the fifth aborting (runtime/hazard.hpp, kNestedPushes). One of
// those pushes is not allowed: with one producer (spsc, spsc_inline, spmc)
// the copy or move that a push runs must not push to the same queue. Such
// a push builds its element in the cell the next push will take until it
// is done, and one of the two elements would be lost; with WTC_CHECK it
// aborts (runtime/own_push.hpp). On the other topologies it may.
//
// A run of pushes from one producer can be batched: batch_begin, then
// push_deferred for each element, then batch_end. The elements become
// visible to consumers together, in order, at batch_end or every
// WTC_BATCH_K elements, whichever comes first; until then they are the
// producer's. One fetch-and-add (general-purpose and mpsc) or one release
// store (the rings) per run instead of one per element.
// The compiler rewrites a loop of pushes into this shape where the program
// allows it (WTC_BATCH, shim/progress.hpp); a program may also write it by
// hand.
//
// A consumer may also wait for an element: pop_wait(T&) moves the oldest
// element out as try_pop(T&) does, waiting until there is one, and returns
// false only once the queue is closed (close()) and empty; pop_wait_for
// gives up after a time as well. How it waits is the queue's wait policy,
// set when the queue is built: spin, park or spin_then_park
// (runtime/waiter.hpp). A queue whose policy can park makes every publish
// (a push, or a batch's publish) wake a sleeping consumer if one is
// announced, at the price of a fence and a read per publish; a spin queue,
// the default, adds a read of the policy and a branch to a push, and its
// waiting consumers spin and then yield the processor, never sleep. The
// queue may be destroyed only once every push has returned, since a push
// wakes sleepers after its element is visible (runtime/waiter.hpp). try_pop is the same on every
// policy. A waiting pop never returns an element that try_pop would not
// have, and close() changes nothing for try_pop: it only stops waiting
// pops from waiting on an empty queue.
//
// No function here, or of the runtime below it, may hand out the queue it
// is called on: return it, store it where the program reads, pass it to a
// callback. The topology analysis takes that for granted when it looks for
// queues that escape (docs/audit.md).
template <typename T>
class queue {
private:
    // The original queue's two-lock list is benchmarks/queues/
    // generic_original.hpp, kept as a baseline.
    using generic_impl = rt::segment_queue<T, true>;
    using mpsc_impl = rt::segment_queue<T, false>;
    // jiffy: the single-consumer form with the one-counter push, held
    // through a pointer, so that its larger object does not grow the
    // queue's for every other implementation.
    using jiffy_impl = rt::segment_queue<T, false, rt::cells_per_segment<T>, 64, rt::no_hooks, true>;
    using ring_impl = rt::spsc_ring<T>;  // spsc and spsc_inline
    using spmc_impl = rt::spmc_queue<T>;

    // Lending needs the element's end to be invisible: it is destroyed in
    // place at the next pop, not when the last shared_ptr to it goes.
    static constexpr bool kInlineOk = std::is_trivially_destructible_v<T>;

    // Called by the constructor only when kInlineOk holds, so that the
    // compiler can tell from the constructor's body whether this element
    // type may be lent. It is a call rather than an argument of the
    // constructor's annotation because ClangIR does not carry annotation
    // arguments yet.
    [[clang::annotate("wtc_queue_inline_ok")]]
    static void inline_ok() {}

    // The implementations beyond the five this queue announces to the
    // compiler, with the tag that selects each (shim/topology.hpp).
    [[clang::annotate("wtc_queue_impl_jiffy")]]
    static void offers_jiffy(int) {}

    // The operations' dispatch keeps the five cases it had before jiffy
    // came and finds jiffy under the default, at the price of one test for
    // the general-purpose queue: with a case of its own the switch became a
    // jump table, an indirect branch in every push and pop, which cost the
    // mpsc queue several percent at one producer and one consumer.
    bool is_jiffy() const { return __builtin_expect(jiffy_, 0); }

    // Exactly one member is alive, the one tag_ names. The union's own
    // constructor and destructor do nothing; the enclosing class constructs
    // and destroys the chosen member explicitly.
    union storage {
        generic_impl generic;
        ring_impl ring;
        mpsc_impl mpsc;
        jiffy_impl* jiffy;
        spmc_impl spmc;
        storage() {}
        ~storage() {}
    };

    // The tag is read by every thread on every operation and never
    // written after construction; the implementation's first line is the
    // producer's private state. The two must not share a 128-byte pair, or
    // the consumer's reads of the tag keep pulling the producer's line into
    // its cache through the adjacent-line prefetcher and every push pays
    // to take it back.
    alignas(128) topology tag_;
    // Whether tag_ is jiffy, apart from it so that the dispatch on tag_
    // keeps its shape (is_jiffy).
    bool jiffy_ = false;
    alignas(128) storage impl_;
    // Its own lines: a consumer that goes to sleep or wakes writes them,
    // and every publish of a queue that can park reads them.
    alignas(128) rt::waiter wait_;
#ifdef WTC_CHECK
    // Shares ownership with every element lent by an spsc_inline queue;
    // anything above one reference is a consumer still holding one.
    std::shared_ptr<void> guard_;

    void check_returned(const char* when) const {
        if (tag_ == topology::spsc_inline && guard_.use_count() != 1) {
            std::fprintf(stderr,
                         "wtc: borrowed element still referenced %s on queue %p\n",
                         when, static_cast<const void*>(this));
            std::abort();
        }
    }
#endif

public:
    // A producer's run of deferred pushes. Raw storage that batch_begin
    // brings to life and batch_end ends, so that it can live in memory the
    // compiler set aside without running a constructor, and costs nothing
    // to declare by hand.
    class batch {
        friend class queue;
        struct state {
            // General-purpose and mpsc: the run so far, constructed in
            // place as it grows and pushed with one fetch-and-add.
            alignas(T) unsigned char run_raw[WTC_BATCH_K * sizeof(T)];
            T* run_at(unsigned i) { return std::launder(reinterpret_cast<T*>(run_raw)) + i; }
            unsigned pending = 0;
        };
        alignas(state) unsigned char raw[sizeof(state)];
        state& get() { return *std::launder(reinterpret_cast<state*>(raw)); }
    };

    [[clang::annotate("wtc_queue_construction")]]
    explicit queue(topology tag = topology::generic) : tag_(tag) {
        if constexpr (kInlineOk) inline_ok();
        offers_jiffy(static_cast<int>(topology::jiffy));
        construct();
    }

    // With a wait policy for pop_wait. The topology is still the first
    // argument, the one the compiler rewrites.
    [[clang::annotate("wtc_queue_construction")]]
    queue(topology tag, wait_policy policy) : tag_(tag), wait_(policy) {
        if constexpr (kInlineOk) inline_ok();
        offers_jiffy(static_cast<int>(topology::jiffy));
        construct();
    }

private:
    void construct() {
        switch (tag_) {
        case topology::spsc_inline:
            if (kInlineOk && rt::readers::room()) {
                rt::readers::hooked();
#ifdef WTC_CHECK
                guard_ = std::shared_ptr<void>(static_cast<void*>(this), [](void*) {});
#endif
            } else {
                tag_ = topology::spsc;
            }
            new (&impl_.ring) ring_impl();
            break;
        case topology::spsc:
            new (&impl_.ring) ring_impl();
            break;
        case topology::mpsc:
            new (&impl_.mpsc) mpsc_impl();
            break;
        case topology::jiffy:
            jiffy_ = true;
            impl_.jiffy = new jiffy_impl();
            break;
        case topology::spmc:
            new (&impl_.spmc) spmc_impl();
            break;
        case topology::generic:
        default:
            tag_ = topology::generic;
            new (&impl_.generic) generic_impl();
            break;
        }
    }

public:
    queue(const queue&) = delete;
    queue& operator=(const queue&) = delete;

    queue(queue&&) = delete;
    queue& operator=(queue&&) = delete;

    ~queue() {
        switch (tag_) {
        case topology::spsc_inline:
#ifdef WTC_CHECK
            // Another thread may still read what it popped last: that stays.
            if (!impl_.ring.read_elsewhere()) check_returned("when the queue is destroyed");
#endif
            impl_.ring.~ring_impl();
            break;
        case topology::spsc:
            impl_.ring.~ring_impl();
            break;
        case topology::mpsc:
            impl_.mpsc.~mpsc_impl();
            break;
        case topology::jiffy:
            delete impl_.jiffy;
            break;
        case topology::spmc:
            impl_.spmc.~spmc_impl();
            break;
        default:
            impl_.generic.~generic_impl();
            break;
        }
    }

    topology tag() const { return tag_; }
    wait_policy policy() const { return wait_.policy(); }

private:
    // Makes the run so far visible: one release store on a ring, one
    // fetch-and-add for the run on the segmented queues; in each, the order
    // the same pushes made one by one would give.
    void publish(typename batch::state& st) {
        const unsigned n = st.pending;
        const bool sleeps = wait_.can_sleep();
        st.pending = 0;
        switch (tag_) {
        case topology::spsc_inline:
        case topology::spsc:
            impl_.ring.publish();
            break;
        case topology::mpsc:
            if (!n) return;
            impl_.mpsc.push_run(st.run_at(0), n);
            for (unsigned i = 0; i < n; ++i) st.run_at(i)->~T();
            break;
        case topology::spmc:
            impl_.spmc.publish();
            break;
        default:
            if (!n) return;
            if (is_jiffy()) impl_.jiffy->push_run(st.run_at(0), n);
            else impl_.generic.push_run(st.run_at(0), n);
            for (unsigned i = 0; i < n; ++i) st.run_at(i)->~T();
            break;
        }
        if (sleeps) wait_.notify(n);
    }

    // The oldest element to f, whichever implementation holds it.
    template <class F>
    bool consume(F&& f) {
        switch (tag_) {
        case topology::spsc_inline:
        case topology::spsc:
            return impl_.ring.consume(f);
        case topology::mpsc:
            return impl_.mpsc.consume(f);
        case topology::spmc:
            return impl_.spmc.consume(f);
        default:
            if (is_jiffy()) return impl_.jiffy->consume(f);
            return impl_.generic.consume(f);
        }
    }

public:

    // Share, or borrow under the spsc_inline tag: the oldest element as a
    // shared_ptr, null when the queue was empty.
    [[clang::annotate("wtc_queue_try_pop")]]
    std::shared_ptr<T> try_pop() {
        if (tag_ == topology::spsc_inline) {
#ifdef WTC_CHECK
            check_returned("at the next try_pop");
#endif
            T* p = impl_.ring.try_pop_borrow();
            if (!p) return std::shared_ptr<T>();
#ifdef WTC_CHECK
            return std::shared_ptr<T>(guard_, p);
#else
            return std::shared_ptr<T>(std::shared_ptr<void>(), p);
#endif
        }
        // The queues call the taker with the element still in its cell and
        // release the cell afterwards, so the taker must not throw: a
        // failed allocation here ends the program, as it would have in the
        // original queue's push.
        std::shared_ptr<T> out;
        consume([&](T&& e) noexcept { out = std::make_shared<T>(std::move(e)); });
        return out;
    }

    // Transfer: the oldest element moved into out; false when the queue was
    // empty, and out is then untouched.
    [[clang::annotate("wtc_queue_try_pop_into")]]
    bool try_pop(T& out) {
#ifdef WTC_CHECK
        check_returned("at the next try_pop");
#endif
        return consume([&](T&& e) noexcept { wtc::rt::move_out<T>(out, std::move(e)); });
    }

    // Transfer, waiting: the oldest element moved into out, as try_pop(T&)
    // does, waiting for one while the queue is empty; false only once the
    // queue is closed and empty, and out is then untouched. It blocks: the
    // compiler's progress check treats it as a wait for another thread on
    // every policy.
    [[clang::annotate("wtc_queue_pop_wait")]]
    bool pop_wait(T& out) {
#ifdef WTC_CHECK
        check_returned("at the next try_pop");
#endif
        return wait_.wait([&]() noexcept { return consume([&](T&& e) noexcept { wtc::rt::move_out<T>(out, std::move(e)); }); });
    }

    // The same, giving up once timeout has passed with the queue empty:
    // false then too. A timeout of zero or less looks once, as try_pop(T&).
    [[clang::annotate("wtc_queue_pop_wait_for")]]
    bool pop_wait_for(T& out, std::chrono::nanoseconds timeout) {
#ifdef WTC_CHECK
        check_returned("at the next try_pop");
#endif
        return wait_.wait_for([&]() noexcept { return consume([&](T&& e) noexcept { wtc::rt::move_out<T>(out, std::move(e)); }); },
                              timeout);
    }

    // From now on a waiting pop that finds the queue empty returns false,
    // and every consumer asleep in one is woken. Elements already pushed
    // are still popped, by either kind of pop. Any thread may call it; it
    // is neither side's operation, so it changes no topology.
    void close() { wait_.close(); }
    bool closed() const { return wait_.closed(); }

    static constexpr bool kCopied = std::is_copy_constructible_v<T> && !never_copied<T>::value;

    // gnu::used: the compiler calls these where the program allows it, so
    // they must be in every module that uses the queue, called or not.
    [[gnu::used, clang::annotate("wtc_queue_batch_begin")]]
    void batch_begin(batch& b) { ::new (static_cast<void*>(b.raw)) typename batch::state(); }

    [[gnu::used, clang::annotate("wtc_queue_push_deferred")]]
    void push_deferred(batch& b, const T& new_value) {
        // A type that cannot be copied is only ever pushed by moving, which
        // the overload below batches; this body exists for the symbol.
        if constexpr (kCopied) {
            typename batch::state& st = b.get();
            switch (tag_) {
            case topology::spsc_inline:
            case topology::spsc:
                impl_.ring.push_deferred(new_value);
                break;
            case topology::spmc:
                impl_.spmc.push_deferred(new_value);
                break;
            case topology::mpsc:
            default:
                ::new (static_cast<void*>(st.run_at(st.pending))) T(new_value);
                break;
            }
            if (++st.pending == WTC_BATCH_K) publish(st);
        } else {
            (void)b; (void)new_value;
            std::abort();
        }
    }

    // The same for a push by rvalue: the element is moved in. The batching
    // pass picks this overload for a push by rvalue and the copying one for
    // a push by const reference, by the overloads' mangled names.
    [[gnu::used, clang::annotate("wtc_queue_push_deferred")]]
    void push_deferred(batch& b, T&& new_value) {
        typename batch::state& st = b.get();
        switch (tag_) {
        case topology::spsc_inline:
        case topology::spsc:
            impl_.ring.push_deferred(std::move(new_value));
            break;
        case topology::spmc:
            impl_.spmc.push_deferred(std::move(new_value));
            break;
        case topology::mpsc:
        default:
            ::new (static_cast<void*>(st.run_at(st.pending))) T(std::move(new_value));
            break;
        }
        if (++st.pending == WTC_BATCH_K) publish(st);
    }

    [[gnu::used, clang::annotate("wtc_queue_batch_end")]]
    void batch_end(batch& b) {
        publish(b.get());
        b.get().~state();
    }

    // A push wakes a consumer asleep in pop_wait, if the policy lets one
    // sleep and one is announced (runtime/waiter.hpp).
    [[clang::annotate("wtc_queue_push")]]
    void push(const T& new_value) {
        const bool sleeps = wait_.can_sleep();
        switch (tag_) {
        case topology::spsc_inline:
        case topology::spsc:
            impl_.ring.push(new_value);
            break;
        case topology::mpsc:
            impl_.mpsc.push(new_value);
            break;
        case topology::spmc:
            impl_.spmc.push(new_value);
            break;
        default:
            if (is_jiffy()) impl_.jiffy->push(new_value);
            else impl_.generic.push(new_value);
            break;
        }
        if (sleeps) wait_.notify(1);
    }

    [[clang::annotate("wtc_queue_push")]]
    void push(T&& new_value) {
        const bool sleeps = wait_.can_sleep();
        switch (tag_) {
        case topology::spsc_inline:
        case topology::spsc:
            impl_.ring.push(std::move(new_value));
            break;
        case topology::mpsc:
            impl_.mpsc.push(std::move(new_value));
            break;
        case topology::spmc:
            impl_.spmc.push(std::move(new_value));
            break;
        default:
            if (is_jiffy()) impl_.jiffy->push(std::move(new_value));
            else impl_.generic.push(std::move(new_value));
            break;
        }
        if (sleeps) wait_.notify(1);
    }

private:
    // push and try_pop with the ring's own code first: one test of the tag,
    // then the few instructions a push or a pop of the ring is, small
    // enough to inline where it is called, which push and try_pop are not.
    // Any other tag goes to push or try_pop. So each does what its original
    // does on every queue, and is only faster on one that runs the ring.
    //
    // The compiler calls these in place of push and try_pop where it knows
    // the queue runs the ring (LowerWTCToCIR.cpp), and finds them by
    // annotation, wtc_impl_<implementation>_<operation>. It knows it of the
    // queues it sees, not of every queue the call will meet: the call may
    // be in an inline function, of which the linker keeps one copy for all
    // the program's files. That is why the tag is still tested.
    //
    // Private, because the analysis counts the threads that push and pop by
    // the calls it lifts, and these are not lifted. gnu::used for the
    // reason given at batch_begin.
    friend struct queue_entry_points;  // runtime/test/waiter_test.cpp

    // What goes to push or try_pop is a copy, where nobody can tell: handed
    // the caller's own element, a call that is never made would still keep
    // that element in memory, and a push would write it there word by word
    // and read it back whole, which the processor stalls on, instead of
    // building it in the ring's slot. The copy takes room in the caller's
    // frame whether it is made or not, hence the limit; up to it, building
    // in place was measured to pay.
    static constexpr bool kCopyUnseen = std::is_trivially_copyable_v<T> && sizeof(T) <= 1024;

    bool runs_ring() const {
        return __builtin_expect(tag_ == topology::spsc || tag_ == topology::spsc_inline, 1);
    }

    [[gnu::used, gnu::always_inline, clang::annotate("wtc_impl_spsc_push"),
      clang::annotate("wtc_impl_spsc_inline_push")]]
    void push_ring(const T& new_value) {
        if constexpr (kCopied) {
            if (!runs_ring()) {
                if constexpr (kCopyUnseen) {
                    const T copy(new_value);
                    return push(copy);
                } else {
                    return push(new_value);
                }
            }
            const bool sleeps = wait_.can_sleep();
            impl_.ring.push(new_value);
            if (__builtin_expect(sleeps, 0)) wait_.notify_one();
        } else {
            (void)new_value;
            std::abort();
        }
    }

    [[gnu::used, gnu::always_inline, clang::annotate("wtc_impl_spsc_push"),
      clang::annotate("wtc_impl_spsc_inline_push")]]
    void push_ring(T&& new_value) {
        if (!runs_ring()) {
            if constexpr (kCopyUnseen) {
                T copy(std::move(new_value));
                return push(std::move(copy));
            } else {
                return push(std::move(new_value));
            }
        }
        const bool sleeps = wait_.can_sleep();
        impl_.ring.push(std::move(new_value));
        if (__builtin_expect(sleeps, 0)) wait_.notify_one();
    }

    // Borrow. The share form has no entry here: it allocates the element it
    // returns, next to which the call and the dispatch are little.
    [[gnu::used, gnu::always_inline, clang::annotate("wtc_impl_spsc_inline_try_pop")]]
    std::shared_ptr<T> try_pop_ring() {
        if (__builtin_expect(tag_ != topology::spsc_inline, 0)) {
            std::shared_ptr<T> other = try_pop();
            return std::shared_ptr<T>(std::move(other));
        }
#ifdef WTC_CHECK
        check_returned("at the next try_pop");
#endif
        T* p = impl_.ring.try_pop_borrow();
        if (!p) return std::shared_ptr<T>();
#ifdef WTC_CHECK
        return std::shared_ptr<T>(guard_, p);
#else
        return std::shared_ptr<T>(std::shared_ptr<void>(), p);
#endif
    }

    [[gnu::used, gnu::always_inline, clang::annotate("wtc_impl_spsc_try_pop_into"),
      clang::annotate("wtc_impl_spsc_inline_try_pop_into")]]
    bool try_pop_ring(T& out) {
        if constexpr (std::is_move_assignable_v<T>) {
            if (!runs_ring()) {
                if constexpr (kCopyUnseen && std::is_default_constructible_v<T>) {
                    T copy;
                    if (!try_pop(copy)) return false;
                    out = std::move(copy);
                    return true;
                } else {
                    return try_pop(out);
                }
            }
#ifdef WTC_CHECK
            check_returned("at the next try_pop");
#endif
            return impl_.ring.consume([&](T&& e) noexcept { wtc::rt::move_out<T>(out, std::move(e)); });
        } else {
            (void)out;
            std::abort();
        }
    }
};

}
