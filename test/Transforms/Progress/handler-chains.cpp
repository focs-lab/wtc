// The progress check names, besides the first chain below each operation
// of a function it fails, one chain for each other kind of blocking step
// the function reaches. A handler that logs through a helper reaches a
// throw in the formatting first; the allocation of the message and the
// lock and condition variable of the queue the message goes to lie
// further on, past a virtual call, and are what a program interrupted in
// them hangs on. With only the first chain, the check named the throw and
// none of those. A kind is named by a short chain, and again, in one note,
// for another function of the program's own that leads to it: the
// condition variable by the wait in Locked::put, whose notify there is
// not named again; the allocator by the message's new in log_line, and
// again by the vector Locked::put appends to. The virtual call is still a
// step whose target is not known, and the constructor of the exception
// one not seen into.
//
// A kind the first chain already ends in is named again too: on_hup's
// first chain is the error mutex's lock, and the queue's lock in
// Locked::put follows as "a lock again".
//
// RUN: %clangxx -std=c++17 -I%shim -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress --mlir-print-op-on-diagnostic=false -o /dev/null 2>&1 | FileCheck %s
//
// CHECK: warning: wtc: on_term(int) is a signal handler, installed by sigaction, so it must be async-signal-safe, but it can block
// CHECK: note: calls log_line(int)
// CHECK: note: calls format(int)
// CHECK: note: which throws: the C++ runtime allocates the exception and unwinds the stack
// CHECK: note: other kinds of blocking step it reaches: a lock, a condition variable, the allocator, a call whose target is not known, a function not seen into
// CHECK: note: calls Locked::put(Message*) by a virtual call
// CHECK: note: calls std::mutex::lock()
// CHECK: note: which waits in the threading library (pthread_mutex_lock)
// CHECK: note: calls Locked::put(Message*) by a virtual call
// CHECK: note: which waits in the threading library (std::condition_variable::wait(std::unique_lock<std::mutex>&))
// CHECK: note: which calls the allocator (operator new(unsigned long))
// CHECK: note: which makes an indirect call whose target is not known here
// CHECK: note: which calls std::invalid_argument::invalid_argument(char const*), whose body is not visible here
// CHECK: note: the allocator again, from Locked::put(Message*), which calls
// CHECK-SAME: the allocator (operator new(unsigned long{{.*}}))
// CHECK: remark: wtc: on_term(int): blocking
//
// CHECK: warning: wtc: on_hup(int) is a signal handler, installed by sigaction, so it must be async-signal-safe, but it can block
// CHECK: note: calls report_error()
// CHECK: note: which waits in the threading library (pthread_mutex_lock)
// CHECK: note: a lock again, from Locked::put(Message*), which waits in
// CHECK-SAME: the threading library (pthread_mutex_lock)
// CHECK: remark: wtc: on_hup(int): blocking

#include <condition_variable>
#include <csignal>
#include <mutex>
#include <stdexcept>
#include <vector>

struct Message {
    int value;
};

std::mutex queue_mutex;
std::condition_variable queue_cv;
Message *slot = nullptr;
std::vector<int> history;

struct Sink {
    virtual ~Sink() = default;
    virtual void put(Message *m) = 0;
};
struct Locked : Sink {
    void put(Message *m) override {
        std::unique_lock<std::mutex> lock(queue_mutex);
        queue_cv.wait(lock, [] { return slot == nullptr; });
        slot = m;
        history.push_back(m->value);
        queue_cv.notify_one();
    }
};

Locked locked;
Sink *sink = &locked;

void format(int n) {
    if (n < 0) throw std::invalid_argument("negative signal");
}

void log_line(int n) {
    format(n);
    sink->put(new Message{n});
}

void on_term(int sig) { log_line(sig); }

std::mutex error_mutex;
long errors = 0;

void report_error() {
    std::lock_guard<std::mutex> lock(error_mutex);
    ++errors;
}

void log_checked(int n) {
    report_error();
    sink->put(new Message{n});
}

void on_hup(int sig) { log_checked(sig); }

int main() {
    struct sigaction sa {};
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, nullptr);
    struct sigaction sb {};
    sb.sa_handler = on_hup;
    sigaction(SIGHUP, &sb, nullptr);
    log_line(0);
}
