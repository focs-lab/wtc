// A requirement reaches a queue through a virtual call, by the class
// hierarchy of the module: a function that logs through a sink's virtual
// member reaches the queue the derived sink pushes to, as a signal handler
// that logs through spdlog's logger::sink_it_ reaches async_logger's
// thread pool. The queue's implementation is then chosen for the
// requirement:
//
//   a function declared lock-free that pushes through a virtual call gets
//   mpsc_settled for its many-producer, one-consumer ring;
//   a signal handler that pushes through a virtual call gets the remark
//   that no implementation meets its requirement, and the warning that the
//   consumer waits for a push in progress, with the virtual call in the
//   chain.
//
// The derived sink that does not push (a null sink) is reached too, and
// asks nothing. The progress check still counts each virtual call as one
// whose target is not known here, which put_lf's declaration fails; the
// build is asked to report, not to fail.
//
// RUN: %clangxx -std=c++17 -I%shim -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress --wtc-progress-report-only --mlir-print-op-on-diagnostic=false -o %t.out.cir 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=IR < %t.out.cir
//
// CHECK-DAG: remark: wtc: specialised: constructor tag rewritten to mpsc_settled, for put_lf(int), declared lock-free
// CHECK-DAG: remark: wtc: no implementation meets a requirement: on_term(int), a signal handler, installed by sigaction: mpsc: its bounded try_push leaves the consumer waiting for a push the handler may interrupt; mpsc_settled: its bounded try_push leaves the consumer waiting for a push the handler may interrupt
// CHECK-DAG: warning: wtc: on_term(int), a signal handler, installed by sigaction, pushes to a queue whose consumer waits for a push in progress (bounded)
// CHECK-DAG: note: calls RingSink::put(int) by a virtual call
//
// IR-LABEL: cir.func {{.*}}@_ZN8LockFree3putEi(
// IR: wtc.queue_push{{.*}}impl = #wtc.impl<mpsc_settled>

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

ring<int> lf_ring, signal_ring;

struct Sink {
    virtual ~Sink() = default;
    virtual void put(int v) = 0;
};
struct NullSink : Sink {
    void put(int) override {}
};
struct RingSink : Sink {
    void put(int v) override { signal_ring.try_push(v); }
};

// Another hierarchy, which the handler's call does not reach.
struct Out {
    virtual ~Out() = default;
    virtual void put(int v) = 0;
};
struct LockFree : Out {
    void put(int v) override { lf_ring.try_push(v); }
};

NullSink null_sink;
LockFree lf_sink;
RingSink ring_sink;
Out *lf_log = &lf_sink;
Sink *log_sink = &ring_sink;
Sink *quiet = &null_sink;

WTC_LOCK_FREE void put_lf(int v) { lf_log->put(v); }

void on_term(int sig) { log_sink->put(sig); }

void producer() {
    put_lf(1);
    log_sink->put(2);
    quiet->put(3);
}

void consumer() {
    int v = 0;
    lf_ring.try_pop(v);
    signal_ring.try_pop(v);
}

int main() {
    struct sigaction sa {};
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, nullptr);
    std::thread a = wtc::spawn(producer), b = wtc::spawn(producer);
    std::thread c = wtc::spawn(consumer);
    a.join();
    b.join();
    c.join();
}
