// wtc::rt::readers: the memory of a lent element, kept for the thread that
// reads it.
//
// A queue may lend an element in place (spsc_ring.hpp, try_pop_borrow). As
// the program is written the element is the reader's own once it is popped:
// the reader may say so by a flag and read on, while another thread, which
// waited for that, destroys the queue. When the reader is done nobody can
// say, but it is done when its thread ends. So where another thread destroys
// the queue, the one block with the lent element is not freed but handed to
// the reader's thread, which frees it as it ends (keep, leave).
//
// Why that is enough. Taken for granted:
//   1. A lent element is used only in the scope that popped it, and the frames
//      of a thread are gone before its pthread keys are destroyed, so the
//      block outlives every use. This is what the compiler proves of a pop
//      (WTCBorrowAnalysis.cpp), and why it lends nothing to a function that is
//      suspended meanwhile, nor in a program with a fused consumer: a frame
//      that moves to another thread may outlive the one that popped. A library
//      that moves stacks between threads is not seen.
//   2. The destruction comes after the last pop, in the order the program
//      makes. The program needs that itself, so the destructor may read which
//      thread popped.
//   3. After its last pop the reader touches nothing of the queue: the
//      shared_ptr it has owns nothing.
//   4. Where the reader's own thread destroys the queue the block is freed at
//      once: the compiler has looked for that in the scope and all it calls.
// Nothing is assumed of who joins whom, of exit(), or of how the thread ends.
//
// What is not freed. The main thread's keys are not destroyed by exit(), and
// a thread may have no place here: it found none free, or it pops after its
// own keys were destroyed, or the key is one that pthread_setspecific would
// allocate for (glibc: from the 33rd of the process on). It is then a reader
// that never ends (g_unknown). So may be, after fork(), in the child, one that
// is not there. What is kept is counted, and past kMost bytes a new queue does
// not lend (room, shim/queue.hpp). A queue built before that adds one block at
// most, of the two and more that it had.
//
// A pop allocates nothing and takes no lock here. A thread's first takes a
// place with at most kTries compare-and-swaps.
//
// As with hazard.hpp, a module must not be unloaded while a thread lives that
// popped in it. Where two modules have a copy each of what is here, the thread
// that popped in one is another to the other, and the block is kept.
#pragma once

#include <pthread.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

// One for the process, whatever the visibility of the build's.
#pragma GCC visibility push(default)

namespace wtc::rt::readers {

// What a block that may be kept begins with.
struct node {
    node* after = nullptr;
    void (*free)(node*) = nullptr;
    std::size_t bytes = 0;
};

inline node g_end;  // ends a list

// A thread's place: null while it is nobody's, else what is kept for the
// thread. The count tells the threads apart that have it one after another.
struct alignas(64) reader {
    std::atomic<node*> kept{nullptr};
    std::atomic<std::uint64_t> count{0};
};

constexpr unsigned kReaders = 256, kTries = 8;
constexpr std::size_t kMost = 64 * 128 * 1024;  // 64 blocks as spsc_ring.hpp makes them

inline reader g_readers[kReaders];
inline reader g_unknown{{&g_end}, {0}};
inline std::atomic<unsigned> g_turn{0};
inline std::atomic<std::size_t> g_bytes{0};
inline pthread_key_t g_key;
inline thread_local reader* t_reader = nullptr;

inline std::size_t bytes() { return g_bytes.load(std::memory_order_relaxed); }
inline bool room() { return bytes() < kMost; }

// The thread ends. A block that comes from now on finds the count moved on or
// the place empty, and is freed by who brings it; or, where another thread has
// taken the place meanwhile, by that one, later than it could be.
inline void leave(void* p) {
    auto* r = static_cast<reader*>(p);
    t_reader = &g_unknown;
    r->count.store(r->count.load(std::memory_order_relaxed) + 1, std::memory_order_release);
    for (node* n = r->kept.exchange(nullptr, std::memory_order_acq_rel); n != &g_end;) {
        node* const after = n->after;
        g_bytes.fetch_sub(n->bytes, std::memory_order_relaxed);
        n->free(n);
        n = after;
    }
}

// Whether threads can have a place. Asked first when a queue that lends is
// built, so that no pop makes the key.
inline bool hooked() {
    static const bool made = [] {
        if (pthread_key_create(&g_key, &leave)) return false;
#ifdef __GLIBC__
        return g_key < 32;  // PTHREAD_KEY_2NDLEVEL_SIZE (hazard.hpp, key_allocates)
#else
        return true;
#endif
    }();
    return made;
}

[[gnu::noinline]] inline reader* enter() {
    if (hooked()) {
        const unsigned at = g_turn.fetch_add(1, std::memory_order_relaxed);
        for (unsigned i = 0; i < kTries; ++i) {
            reader& r = g_readers[(at + i) % kReaders];
            node* nobody = nullptr;
            if (r.kept.load(std::memory_order_relaxed) ||
                !r.kept.compare_exchange_strong(nobody, &g_end, std::memory_order_acq_rel, std::memory_order_relaxed))
                continue;
            if (pthread_setspecific(g_key, &r) == 0) return t_reader = &r;
            r.kept.store(nullptr, std::memory_order_release);
            break;
        }
    }
    return t_reader = &g_unknown;
}

// The calling thread, and its count.
inline reader* mine() {
    reader* const r = t_reader;
    return __builtin_expect(r != nullptr, 1) ? r : enter();
}
inline std::uint64_t count(const reader* r) { return r->count.load(std::memory_order_relaxed); }

// Whether that is another thread and may still run. Once it has ended, all
// it did comes before this.
inline bool elsewhere(const reader* r, std::uint64_t count) {
    return (r != t_reader || r == &g_unknown) && r->count.load(std::memory_order_acquire) == count &&
           r->kept.load(std::memory_order_acquire);
}

// Leaves the block to its reader, or says that it is to be freed now.
inline bool keep(reader* r, std::uint64_t count, node* n) {
    if (!elsewhere(r, count)) return false;
    g_bytes.fetch_add(n->bytes, std::memory_order_relaxed);
    node* head = r->kept.load(std::memory_order_acquire);
    while (head) {
        n->after = head;
        if (r->kept.compare_exchange_weak(head, n, std::memory_order_release, std::memory_order_acquire)) return true;
    }
    g_bytes.fetch_sub(n->bytes, std::memory_order_relaxed);
    return false;
}

}  // namespace wtc::rt::readers

#pragma GCC visibility pop
