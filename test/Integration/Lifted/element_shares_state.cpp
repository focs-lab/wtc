// An element whose assignment keeps a total, or whose copies count
// themselves behind a pointer, neither atomic: the queue's mutex guarded
// them, and the substitute moves elements without it. (ATOMIC) and (LOCKED)
// have a guard of their own, and (OWN) changes nothing but the element.
//
// RUN: %wtc_cc --lift -O1 -DTOTAL %s -o %t.total.exe 2>&1 | FileCheck %s --check-prefix=TOTAL
// RUN: %t.total.exe
// RUN: %wtc_cc --lift -O1 -DCOUNTED %s -o %t.counted.exe 2>&1 | FileCheck %s --check-prefix=COUNTED
// RUN: %t.counted.exe
// RUN: %wtc_cc --lift -O1 -DATOMIC %s -o %t.atomic.exe 2>&1 | FileCheck %s --check-prefix=LIFTED
// RUN: %t.atomic.exe
// RUN: %wtc_cc --lift -O1 -DLOCKED %s -o %t.locked.exe 2>&1 | FileCheck %s --check-prefix=LIFTED
// RUN: %t.locked.exe
// RUN: %wtc_cc --lift -O1 -DOWN %s -o %t.own.exe 2>&1 | FileCheck %s --check-prefix=LIFTED
// RUN: %t.own.exe
//
// TOTAL: locked queue q_ in Q<Task> not lifted: (e) the element's own code, which Q<Task>::{{.*}} runs with the mutex held, changes total, and nothing else guards that
// COUNTED: locked queue q_ in Q<Task> not lifted: (e) the element's own code, which Q<Task>::{{.*}} runs with the mutex held, changes a count behind a pointer
// LIFTED: locked queue q_ in Q<Task> lifted (

#include <atomic>
#include <cstdio>
#include <deque>
#include <mutex>
#include <queue>
#include <thread>

#ifdef ATOMIC
std::atomic<long> total{0};
#else
long total = 0;
#endif
std::mutex totals;

struct Task {
    int id = 0;
#ifdef COUNTED
    long* uses = nullptr;
    Task() = default;
    Task(int i, long* u) : id(i), uses(u) {}
    Task(const Task& o) : id(o.id), uses(o.uses) {
        if (uses) ++*uses;
    }
    Task& operator=(Task&& o) {
        id = o.id;
        uses = o.uses;
        if (uses) ++*uses;
        return *this;
    }
#else
    Task() = default;
    explicit Task(int i) : id(i) {}
    Task(const Task& o) : id(o.id) {}
    Task& operator=(Task&& o) {
#ifdef LOCKED
        std::lock_guard<std::mutex> l(totals);
#endif
#ifndef OWN
        total += 1;
#endif
        id = o.id;
        return *this;
    }
#endif
};

template <class T>
class Q {
    std::queue<T> q_;
    std::mutex m_;

public:
    void push(const T& v) {
        std::lock_guard<std::mutex> l(m_);
        q_.push(v);
    }
    bool pop(T& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }
};

Q<Task> q;
std::atomic<int> left{40000};

int main() {
#ifdef COUNTED
    static long uses = 0;
    auto make = [](int i) { return Task(i, &uses); };
#else
    auto make = [](int i) { return Task(i); };
#endif
    std::thread t[4];
    for (int k = 0; k < 2; ++k) t[k] = std::thread([&] { for (int i = 0; i < 20000; ++i) q.push(make(i)); });
    for (int k = 2; k < 4; ++k)
        t[k] = std::thread([] {
            Task out;
            while (left.load() > 0)
                if (q.pop(out)) --left;
        });
    for (auto& x : t) x.join();
#ifdef COUNTED
    return uses != 80000;
#elif defined(OWN)
    return total != 0;
#elif defined(TOTAL)
    return total != 40000;
#else
    return total < 40000;  // the substitute may move an element more often
#endif
}
