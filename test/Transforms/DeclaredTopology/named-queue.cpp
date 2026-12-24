// A queue class of the program's own, written with atomics, whose class and
// operations the user names: its threads are checked as those of the known
// libraries' classes are. Without the name it is not looked at.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: not wtc-opt %t.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=hft::Ring:push:pop;hft::Fan:put,put_all:take:mpsc" -o /dev/null 2>&1 | FileCheck %s
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis -o /dev/null 2>&1 | FileCheck %s --check-prefix=SILENT --allow-empty
// RUN: not wtc-opt %t.cir --queue-ownership-analysis=named-queues=hft::Ring:push -o /dev/null 2>&1 | FileCheck %s --check-prefix=BAD
//
// CHECK-DAG: remark: wtc: queue @events: declared spsc (by its type), verified in this translation unit
// CHECK-DAG: error: wtc: queue @commands is declared spsc (by its type) but 2 threads push to it
// CHECK-DAG: remark: wtc: queue @results: declared mpsc (by its type), verified in this translation unit
// CHECK-DAG: error: wtc: queue @replies is declared mpsc (by its type) but 2 threads pop from it
// SILENT-NOT: declared
// BAD: error: wtc: named-queues: 'hft::Ring:push' is not Class:push[,push...]:pop[,pop...][:spsc|mpsc|spmc]

#include <atomic>
#include <thread>

namespace hft {
template <typename T, unsigned N>
class Ring {
    std::atomic<unsigned> head_{0}, tail_{0};
    T buf_[N];

public:
    struct Stats { void push(int) {} };  // not the ring's own push
    bool push(const T& v) {
        const unsigned h = head_.load(std::memory_order_relaxed), next = (h + 1) % N;
        if (next == tail_.load(std::memory_order_acquire)) return false;
        buf_[h] = v;
        head_.store(next, std::memory_order_release);
        return true;
    }
    bool pop(T& v) {
        const unsigned t = tail_.load(std::memory_order_relaxed);
        if (t == head_.load(std::memory_order_acquire)) return false;
        v = buf_[t];
        tail_.store((t + 1) % N, std::memory_order_release);
        return true;
    }
    bool empty() const { return head_.load() == tail_.load(); }
};
template <typename T>
class Fan {
    std::atomic<T> last_{};

public:
    void put(T v) { last_.store(v); }
    void put_all(T v) { put(v); }
    bool take(T& v) { v = last_.exchange(T()); return v != T(); }
};
}  // namespace hft

hft::Ring<int, 64> events, commands;
hft::Fan<int> results, replies;
hft::Ring<int, 64>::Stats stats;

void market() { events.push(1); stats.push(1); results.put(1); }
void web() { commands.push(1); stats.push(1); results.put_all(2); replies.put(1); }
void engine() {
    int v;
    events.pop(v);
    commands.pop(v);
    commands.push(v);  // it posts commands to itself
    results.take(v);
    replies.take(v);
}
void other() { int v; replies.take(v); }

int main() {
    std::thread a(market), b(web), c(engine), d(other);
    if (!events.empty()) commands.empty();
    a.join();
    b.join();
    c.join();
    d.join();
}
