// The consumer's thread was started with a signal held back, and its producer
// lets it in: the handler, which waits for what the consumer is in the midst
// of, never finds it at work on its own thread. The producer that holds the
// signal back as well runs its consumer as ever.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OPEN
// RUN: timeout 60 %t.exe both | FileCheck %s --check-prefix=HELD
//
// CHECK: fuse: the consumer runs on its producer's thread
// OPEN: 199990000 torn 0 ticks some, none with the producer
// HELD: 199990000 torn 0 ticks none, most with the producer

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <csignal>
#include <cstring>
#include <sys/time.h>
#include <unistd.h>
Ring<int, 64> q;
std::atomic<unsigned> turn{0};
std::atomic<long> a{0}, b{0}, torn{0}, ticks{0};
void on(int) {
    for (;;) {
        const unsigned t = turn.load();
        if (t & 1) continue;
        const long x = a.load(), y = b.load();
        if (turn.load() != t) continue;
        torn += x != y;
        break;
    }
    ++ticks;
}
struct Thread {
    char name[64] = {};
    Thread() {
        if (readlink("/proc/thread-self", name, sizeof name - 1) < 0) name[0] = '?';
    }
};
int main(int argc, char **) {
    const Thread producer;
    const bool both = argc > 1;
    std::signal(SIGALRM, on);
    sigset_t alarm, before;
    sigemptyset(&alarm);
    sigaddset(&alarm, SIGALRM);
    pthread_sigmask(SIG_BLOCK, &alarm, &before);
    int here = 0;
    std::thread consumer([&] {
        for (int i = 0; i < 20000; ++i) {
            int v;
            while (!q.pop(v));
            ++turn;
            a += v;
            for (int k = 0; k < 100; ++k) __builtin_ia32_pause();
            b += v;
            ++turn;
            if (i % 64 == 63) here += !strcmp(Thread().name, producer.name);
        }
    });
    if (!both) pthread_sigmask(SIG_SETMASK, &before, nullptr);
    itimerval each{{0, 1000}, {0, 1000}}, none{};
    setitimer(ITIMER_REAL, &each, nullptr);
    for (int i = 0; i < 20000; ++i) while (!q.push(i));
    consumer.join();
    setitimer(ITIMER_REAL, &none, nullptr);
    printf("%ld torn %ld ticks %s, %s with the producer\n", a.load(), torn.load(), ticks > 3 ? "some" : "none",
           here > 100 ? "most" : here ? "some" : "none");
}
