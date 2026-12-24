// Threads that take turns. A queue for one producer may have several, if
// every push holds one mutex: the declaration holds. Where one push does
// not, the check names each push with the mutex it holds, and that one with
// none: a gateway thread that posts a command of its own when its queue
// overflows, past the function that all the others go through.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -fclangir -emit-cir -DPAST %s -o %t.past.cir
// RUN: not wtc-opt %t.past.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s --check-prefix=PAST
// RUN: %clangxx -std=c++17 -fclangir -emit-cir -DOTHER_MUTEX %s -o %t.two.cir
// RUN: not wtc-opt %t.two.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s --check-prefix=TWO
//
// CHECK: remark: wtc: queue @engine.commands_: declared spsc (by its type), verified in this translation unit: its producers take turns under the mutex push_mutex_
// PAST: error: wtc: queue @engine.commands_ is declared spsc (by its type) but 3 threads push to it
// PAST-DAG: note: push in Engine::post(int), under the mutex push_mutex_
// PAST-DAG: note: push in Engine::on_tick(), no mutex held
// TWO: error: wtc: queue @engine.commands_ is declared spsc (by its type) but 3 threads push to it
// TWO-DAG: note: push in Engine::post(int), under the mutex push_mutex_
// TWO-DAG: note: push in Engine::on_tick(), under the mutex other_mutex_

#include <atomic>
#include <mutex>
#include <thread>

template <typename T>
class Ring {
    std::atomic<unsigned> head_{0}, tail_{0};
    T buf_[64];

public:
    bool push(const T& v) {
        const unsigned h = head_.load(std::memory_order_relaxed), next = (h + 1) % 64;
        if (next == tail_.load(std::memory_order_acquire)) return false;
        buf_[h] = v;
        head_.store(next, std::memory_order_release);
        return true;
    }
    bool pop(T& v) {
        const unsigned t = tail_.load(std::memory_order_relaxed);
        if (t == head_.load(std::memory_order_acquire)) return false;
        v = buf_[t];
        tail_.store((t + 1) % 64, std::memory_order_release);
        return true;
    }
};

class Engine {
    Ring<int> commands_;
    std::mutex push_mutex_, other_mutex_;

public:
    bool post(int c) {
        std::lock_guard<std::mutex> l(push_mutex_);
        return commands_.push(c);
    }
    void on_tick() {
#if defined(PAST)
        commands_.push(1);
#elif defined(OTHER_MUTEX)
        std::lock_guard<std::mutex> l(other_mutex_);
        commands_.push(1);
#else
        post(1);
#endif
    }
    void run() { int c; while (commands_.pop(c)) {} }
};

Engine engine;

int main() {
    std::thread web([] { engine.post(2); }), api([] { engine.post(3); }), gateway([] { engine.on_tick(); });
    std::thread consumer([] { engine.run(); });
    web.join();
    api.join();
    gateway.join();
    consumer.join();
}
