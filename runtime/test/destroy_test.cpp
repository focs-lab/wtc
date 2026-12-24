// The thread that takes the last element of a queue frees it, while a pop
// that took an earlier one is still moving it out (hazard.hpp, inside and
// dispose), and the thread that finds a pushed element frees the queue the
// push has just left (waiter::can_sleep). Under ThreadSanitizer, and with
// AddressSanitizer, that the memory is not read after.
#include "../../shim/lifted.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace {

// Slow to move for its first element, so that the next is taken meanwhile.
struct element {
    int v = -1;
    std::string text;
    element() = default;
    explicit element(int v) : v(v), text("an element's text, long enough for the heap") {}
    element(element&& o) noexcept : v(o.v), text(std::move(o.text)) {}
    element& operator=(element&& o) noexcept {
        if (o.v == 0)
            for (int i = 0; i < 200; ++i) std::this_thread::yield();
        v = o.v;
        text = std::move(o.text);
        return *this;
    }
};

using C = std::queue<element>;
using L = wtc::lifted<C>;
struct holder { alignas(C) unsigned char raw[sizeof(C)]; C* at() { return reinterpret_cast<C*>(raw); } };

int wrong = 0;

void last_pop_frees(wtc::topology tag, bool waits, int consumers) {
    for (int round = 0; round < 60; ++round) {
        auto* q = new holder;
        L::construct(q->at(), tag, waits);
        for (int i = 0; i < consumers; ++i) L::push(q->at(), element(i));
        std::vector<std::thread> threads;
        std::atomic<int> bad{0};
        for (int i = 0; i < consumers; ++i)
            threads.emplace_back([&, q] {
                element e;
                if (!(waits ? L::pop_wait(q->at(), e) : L::try_pop(q->at(), e))) ++bad;
                else if (e.text.size() < 20) ++bad;
                if (e.v != consumers - 1) return;
                L::destroy(q->at());   // the others took theirs before
                delete q;
            });
        for (auto& t : threads) t.join();
        wrong += bad;
    }
}

// The pops wait for their elements, and one woken still has the queue's
// waiter to leave when the other has taken the last. The producer is done
// first, as a condition variable notified after the unlock asks.
void waiting_pops() {
    for (int round = 0; round < 2000; ++round) {
        auto* q = new holder;
        L::construct(q->at(), wtc::topology::generic, true);
        std::atomic<bool> pushed{false};
        std::vector<std::thread> threads;
        std::atomic<int> bad{0};
        for (int i = 0; i < 2; ++i)
            threads.emplace_back([&, q] {
                element e;
                if (!L::pop_wait(q->at(), e)) ++bad;
                if (e.v != 2) return;
                while (!pushed.load(std::memory_order_acquire)) {}
                L::destroy(q->at());
                delete q;
            });
        // Pushed about when the pops, tired of spinning, announce that they
        // will sleep and look once more: a pop that takes its element then
        // has the announcement to take back.
        const auto until = std::chrono::steady_clock::now() + std::chrono::nanoseconds(wtc::rt::waiter::kSpinNs + 200 * (round % 200));
        while (std::chrono::steady_clock::now() < until) {}
        L::push(q->at(), element(0));
        L::push(q->at(), element(2));
        pushed.store(true, std::memory_order_release);
        for (auto& t : threads) t.join();
        wrong += bad;
    }
}

// No waiting pop, so a push wakes nobody: whoever has its element may free
// the queue.
void popped_and_freed(wtc::topology tag) {
    for (int round = 0; round < 400; ++round) {
        auto* q = new holder;
        L::construct(q->at(), tag, false);
        std::thread producer([q] { L::push(q->at(), element(1)); });
        element e;
        while (!L::try_pop(q->at(), e)) std::this_thread::yield();
        L::destroy(q->at());
        delete q;
        if (e.v != 1) ++wrong;
        producer.join();
    }
}

}  // namespace

int main() {
    for (bool waits : {false, true})
        for (int n : {2, 4}) {
            last_pop_frees(wtc::topology::generic, waits, n);
            last_pop_frees(wtc::topology::spmc, waits, n);
        }
    waiting_pops();
    for (auto tag : {wtc::topology::generic, wtc::topology::spsc, wtc::topology::spmc, wtc::topology::mpsc}) popped_and_freed(tag);
    std::printf("wrong %d\n", wrong);
    return wrong != 0;
}
