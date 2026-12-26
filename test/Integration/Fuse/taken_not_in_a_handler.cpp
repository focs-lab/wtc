// A handler for a signal aimed at the producer's thread runs the same code as
// the consumer, and may come in the midst of it. The consumer is not taken to
// its own thread out of the handler: the signal would stay blocked for the
// producer's. And a mutex let go of that was not held is not one less.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 40 errors 20 ticking 1

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <ctime>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>
Ring<int, 64> q;
std::atomic<long> ticks{0};
std::atomic<int> zero{0};
pthread_mutex_t m;
int errors, done;
using Clock = std::chrono::steady_clock;
void work(int us) {
    for (const auto t = Clock::now(); Clock::now() - t < std::chrono::microseconds(us + zero.load());) {}
}
void tick(int) {
    ++ticks;
    work(4000);
}
void eat() {
    for (int i = 0; i < 40; ++i) {
        int v;
        while (!q.pop(v));
        work(1000);
        ++done;
        if (i < 20) continue;  // the lock takes it to its own thread
        errors += pthread_mutex_unlock(&m) == EPERM;
        pthread_mutex_lock(&m);
        errors += pthread_mutex_unlock(&m) != 0;
    }
}
int main() {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&m, &a);
    std::signal(SIGUSR1, tick);
    sigevent e{};
    e.sigev_notify = SIGEV_THREAD_ID;
    e.sigev_signo = SIGUSR1;
    e._sigev_un._tid = static_cast<pid_t>(syscall(SYS_gettid));
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &e, &timer)) return 1;
    itimerspec each{{0, 7000000}, {0, 7000000}};
    timer_settime(timer, 0, &each, nullptr);
    std::thread t(eat);
    for (int i = 0; i < 40; ++i) {
        work(500);
        while (!q.push(i));
    }
    t.join();
    const long was = ticks;
    for (const auto t = Clock::now(); ticks - was <= 5 && Clock::now() - t < std::chrono::seconds(1);) {}
    printf("%d errors %d ticking %d\n", done, errors, ticks - was > 5);
}
