// A requirement follows a virtual call into the functions the module's
// own vtables hold in its slot, even when a vtable the module only
// declares may also be the object's. Here the base's destructor is
// defined in another translation unit, so Sink's vtable is only declared;
// RingSink, defined here, pushes, and the handler's requirement reaches
// its push: the remark that no implementation meets it and the warning on
// the push. The delegation of critical sections, which must know every
// target, still leaves such a call unresolved
// (test/Transforms/DelegateSections/declared_vtable.cpp).
//
// RUN: %clangxx -std=c++17 -I%shim -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress --wtc-progress-report-only --mlir-print-op-on-diagnostic=false -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: remark: wtc: no implementation meets a requirement: on_term(int), a signal handler, installed by sigaction: mpsc: its bounded try_push leaves the consumer waiting for a push the handler may interrupt
// CHECK-DAG: warning: wtc: on_term(int), a signal handler, installed by sigaction, pushes to a queue whose consumer waits for a push in progress (bounded)
// CHECK-DAG: note: calls RingSink::put(int) by a virtual call

#include "progress.hpp"
#include "queue.hpp"
#include "thread.hpp"

#include <csignal>

// A bounded queue of a runtime that offers the settled rings and the
// rings of indices (as in requirements.cpp).
template <class T>
struct ring {
    [[clang::annotate("wtc_queue_impl_scq")]] static void offers_scq(int, unsigned) {}
    [[clang::annotate("wtc_queue_impl_mpsc_settled")]] static void offers_mpsc_settled(int) {}
    [[clang::annotate("wtc_queue_construction")]] explicit ring(wtc::topology t = wtc::topology::generic) : tag(t) {
        offers_scq(15, 128);
        offers_mpsc_settled(19);
    }
    [[clang::annotate("wtc_queue_try_push"), clang::annotate("wtc_queue_bounded")]] bool try_push(const T &v) {
        last = v;
        return true;
    }
    [[clang::annotate("wtc_queue_try_pop_into"), clang::annotate("wtc_queue_bounded")]] bool try_pop(T &v) {
        v = last;
        return true;
    }
    wtc::topology tag;
    T last{};
};

ring<int> signal_ring;

struct Sink {
    virtual ~Sink();  // defined in another translation unit
    virtual void put(int v) = 0;
};
struct RingSink : Sink {
    void put(int v) override { signal_ring.try_push(v); }
};

// RingSink's constructor runs Sink's, which names Sink's vtable.
Sink *log_sink = new RingSink;

void on_term(int sig) { log_sink->put(sig); }

void producer() { log_sink->put(2); }

void consumer() {
    int v = 0;
    signal_ring.try_pop(v);
}

int main() {
    struct sigaction sa {};
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, nullptr);
    std::thread a = wtc::spawn(producer), b = wtc::spawn(producer), c = wtc::spawn(consumer);
    a.join();
    b.join();
    c.join();
}
