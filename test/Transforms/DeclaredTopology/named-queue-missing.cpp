// A queue class the user names, or a function of one, that is not in the
// program leaves nothing to check, and that must not look like a check that
// found nothing wrong: a slip in the name passed for one until 26 Dec 2026.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: not wtc-opt %t.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=hft::Rong:push:pop" -o /dev/null 2>&1 | FileCheck %s --check-prefix=CLASS
// RUN: not wtc-opt %t.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=hft::Ring:push:pop;Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s --check-prefix=SPACE
// RUN: not wtc-opt %t.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=hft::Ring:pusj:pop" -o /dev/null 2>&1 | FileCheck %s --check-prefix=PUSH
// RUN: not wtc-opt %t.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=hft::Ring:push:pop_all" -o /dev/null 2>&1 | FileCheck %s --check-prefix=POP
//
// One name of several missing: the others are checked, and a warning says
// which was not found.
// RUN: wtc-opt %t.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=hft::Ring:push,push_al:pop" -o /dev/null 2>&1 | FileCheck %s --check-prefix=ONE
//
// A class in an unnamed namespace, one in another class's template instance,
// and one named twice are found. The driver takes the spaces of a name
// out, which a pass's option cannot hold.
// RUN: wtc-opt %t.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=(anonymousnamespace)::Mail:post:take;Outer<int,4>::Slot:put:get;hft::Ring:push:pop;hft::Ring:push:empty" -o /dev/null 2>&1 | FileCheck %s --check-prefix=FOUND
//
// RUN: %wtc_cc -std=c++17 --check-queue "(anonymous namespace)::Mail:post:take" --check-queue "Outer<int, 4>::Slot:put:get" --check-queue hft::Ring:push:pop %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=FOUND
// RUN: not %wtc_cc -std=c++17 --check-queue Mail:post:take %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=UNNAMED
//
// A file that is one of several the check does not see may leave the class
// to the others: a warning, there and where such files are linked.
// RUN: wtc-opt %t.cir --lift-cir-to-wtc "--queue-ownership-analysis=open-world=true named-queues=hft::Rong:push:pop" -o /dev/null 2>&1 | FileCheck %s --check-prefix=PART
// RUN: %wtc_cc -c -std=c++17 --check-queue hft::Rong:push:pop %s -o %t.o 2>&1 | FileCheck %s --check-prefix=PART
// RUN: echo elsewhere > %t.names
// RUN: wtc-opt %t.cir --lift-cir-to-wtc "--queue-ownership-analysis=named-elsewhere=%t.names named-queues=hft::Rong:push:pop" -o /dev/null 2>&1 | FileCheck %s --check-prefix=PART
//
// CLASS: error: wtc: named-queues: no function of a class 'hft::Rong' is here, so nothing was checked for it
// CLASS: note: there is a class 'hft::Ring'
// SPACE: error: wtc: named-queues: no function of a class 'Ring' is here, so nothing was checked for it
// SPACE: note: there is a class 'hft::Ring'
// PUSH: error: wtc: named-queues: no push of 'hft::Ring' named 'pusj' is here, so nothing was checked for it
// PUSH: note: its functions here: 'empty', 'pop', 'push'
// POP: error: wtc: named-queues: no pop of 'hft::Ring' named 'pop_all' is here, so nothing was checked for it
// ONE: warning: wtc: named-queues: no push of 'hft::Ring' named 'push_al' is here; those named beside it are checked without it
// ONE: remark: wtc: queue @events: declared spsc (by its type), verified in this translation unit
// FOUND-NOT: named-queues:
// FOUND-DAG: queue {{.*}}mail: declared spsc (by its type), verified
// FOUND-DAG: queue @slot: declared spsc (by its type), verified
// FOUND-DAG: queue @events: declared spsc (by its type), verified
// UNNAMED: note: there is a class '(anonymous namespace)::Mail'
// PART: warning: wtc: named-queues: no function of a class 'hft::Rong' is here, so nothing was checked for it in this file; other files of the program are not seen

#include <atomic>
#include <thread>

namespace hft {
template <typename T, unsigned N>
class Ring {
    std::atomic<unsigned> head_{0}, tail_{0};
    T buf_[N];

public:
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
    bool pop_all() { return false; }  // nothing uses it, so no module has it
    bool empty() const { return head_.load() == tail_.load(); }
};
}  // namespace hft

namespace {
struct Mail {
    std::atomic<int> v{0};
    void post(int x) { v.store(x); }
    int take() { return v.exchange(0); }
};
}  // namespace

template <typename T, int N>
struct Outer {
    struct Slot {
        std::atomic<T> v[N];
        void put(T x) { v[0].store(x); }
        T get() { return v[0].exchange(0); }
    };
};

hft::Ring<int, 64> events;
static Mail mail;
Outer<int, 4>::Slot slot;

int main() {
    std::thread a([] { events.push(1), mail.post(1), slot.put(1); });
    int v;
    if (!events.empty()) events.pop(v);
    mail.take();
    slot.get();
    a.join();
}
