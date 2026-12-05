// What a function of the system's headers reaches is summarised once per
// kind of blocking step and kept; a summary made while a call cycle
// through it is still being walked lacks what the cycle's outer function
// reaches, and is not kept. Two functions of a header under /usr/ call
// each other: sys_a signals a condition variable and calls sys_b; sys_b
// takes a lock and calls sys_a. on_a's report is built first, and walks
// sys_b inside sys_a's cycle; on_b's report must still name the condition
// variable sys_b reaches through sys_a.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress --mlir-print-op-on-diagnostic=false -o /dev/null 2>&1 | FileCheck %s
//
// CHECK: warning: wtc: on_a(int) is a signal handler, installed by signal, so it must be async-signal-safe, but it can block
// CHECK: warning: wtc: on_b(int) is a signal handler, installed by signal, so it must be async-signal-safe, but it can block
// CHECK: note: which waits in the threading library (pthread_mutex_lock)
// CHECK: note: other kinds of blocking step it reaches: a condition variable
// CHECK: note: which waits in the threading library (pthread_cond_signal)

#include <csignal>
#include <pthread.h>

pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t cv = PTHREAD_COND_INITIALIZER;

# 1 "/usr/include/wtc_test_cycle.h" 1 3
static void sys_b(int n);
static void sys_a(int n) {
    if (n > 0) sys_b(n - 1);
    pthread_cond_signal(&cv);
}
static void sys_b(int n) {
    pthread_mutex_lock(&m);
    if (n > 0) sys_a(n - 1);
    pthread_mutex_unlock(&m);
}
# 37 "handler-chains-cycle.cpp" 2

void on_a(int) { sys_a(2); }
void on_b(int) { sys_b(2); }

int main() {
    signal(SIGINT, on_a);
    signal(SIGTERM, on_b);
}
