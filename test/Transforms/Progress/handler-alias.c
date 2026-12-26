// A signal handler and a thread at real-time priority named by an alias: what
// runs is the aliasee, and it is checked. Neither was, without a word.
//
// REQUIRES: x86_64-cir
// RUN: %clang --target=x86_64-unknown-linux-gnu -std=gnu11 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-check-progress -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: warning: wtc: allocates is a signal handler, installed by signal, so it must be async-signal-safe, but it can block
// CHECK-DAG: warning: wtc: locks is a thread at real-time priority (SCHED_FIFO, pthread_setschedparam), so it must be wait-free but for waits for data, but it can block

#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>

void *kept;
pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

void allocates(int s) { kept = malloc(s); }
void on_term(int s) __attribute__((alias("allocates")));

void *locks(void *p) {
    pthread_mutex_lock(&m);
    pthread_mutex_unlock(&m);
    return p;
}
void *worker(void *p) __attribute__((alias("locks")));

int main(void) {
    signal(SIGTERM, on_term);
    pthread_t t;
    pthread_create(&t, NULL, worker, NULL);
    struct sched_param p = {.sched_priority = 5};
    pthread_setschedparam(t, SCHED_FIFO, &p);
    pthread_join(t, NULL);
}
