// State two threads share where no class's field, or no call by name, shows
// it. Each of these was once left out of the report, or called the path's
// own: a copyable struct in main's frame, handed to both by std::ref; a
// handler stored in a struct that goes to the library; what a table of
// functions calls; a pointer to a field handed to another thread.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --wtc-path-report=root=Engine::path -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: path: the global hits written here: other threads' code writes it
// CHECK-DAG: note: written by on_signal
// CHECK-DAG: path: the global orders written here: other threads' code reads it
// CHECK-DAG: note: read by watch
// CHECK-DAG: path: Engine::beat_ written here: its address is kept, and may be used where it is not named
// CHECK-DAG: note: copied as values, not followed by field, and other threads' code reaches some by reference; look for one object both share: Stats

#include <atomic>
#include <functional>
#include <signal.h>
#include <string.h>
#include <thread>

struct Stats { long n = 0; };
long hits, orders;

void on_signal(int) { hits = 0; }
void add(int k) { orders += k; }
void del(int k) { orders -= k; }
struct Command { const char* name; void (*run)(int); };
Command table[] = {{"add", add}, {"del", del}};

struct Engine {
    long beat_ = 0;
    void path(Stats& s, int k) {
        ++beat_;
        ++hits;
        ++s.n;
        table[k & 1].run(k);
    }
    void start(Stats& s);
};
void reset(long* p) { *p = 0; }
void watch(Stats& s) { s.n = orders; }
void Engine::start(Stats& s) {
    std::thread a(&Engine::path, this, std::ref(s), 1), b(watch, std::ref(s)), c(reset, &beat_);
    a.join();
    b.join();
    c.join();
}

int main() {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGUSR1, &sa, nullptr);
    static Engine e;
    Stats s;
    Stats before = s;
    e.start(s);
    return before.n == 0 ? 0 : 1;
}
