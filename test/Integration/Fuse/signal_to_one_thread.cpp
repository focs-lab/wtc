// A signal for the producer's thread alone, asked for in ways that only the
// arguments tell of, before the consumer starts or in the midst of its work. Its
// handler waits for what the consumer is in the midst of. The consumer goes to
// its own thread first and stays there. A signal for the program changes nothing.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: bash -c 'for how in 0 1 2 3 4; do for late in 0 1; do timeout 60 %t.exe $how $late || echo hangs; done; done' | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --fuse q --fuse-elastic --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe
// RUN: bash -c 'for how in 0 1 2 3 4; do timeout 60 %t.exe $how 1 || echo hangs; done' | FileCheck %s --check-prefix=ELASTIC
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: timer 199990000 torn 0 ticks some, with the producer none
// OUT-NEXT: timer 199990000 torn 0 ticks some, with the producer none
// OUT-NEXT: owner 199990000 torn 0 ticks some, with the producer none
// OUT-NEXT: owner 199990000 torn 0 ticks some, with the producer none
// OUT-NEXT: call 199990000 torn 0 ticks some, with the producer none
// OUT-NEXT: call 199990000 torn 0 ticks some, with the producer none
// OUT-NEXT: timer's call 199990000 torn 0 ticks some, with the producer none
// OUT-NEXT: timer's call 199990000 torn 0 ticks some, with the producer none
// OUT-NEXT: program 199990000 torn 0 ticks none, with the producer some
// OUT-NEXT: program 199990000 torn 0 ticks none, with the producer some
// OUT-NOT: hangs
// ELASTIC-COUNT-5: 199990000 torn 0
// ELASTIC-NOT: hangs

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
Ring<int, 64> q;
std::atomic<unsigned> turn{0};
std::atomic<long> a{0}, b{0}, torn{0}, ticks{0};
std::atomic<int> taken{0};
std::atomic<bool> armed{false}, over{false};
int ends[2];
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
// The command and what goes with it are numbers here, as in many a wrapper.
__attribute__((noinline)) int control(int d, int command, unsigned long with) { return fcntl(d, command, with); }
__attribute__((noinline)) long call(long n, long x, long y, long z) { return syscall(n, x, y, z); }
void arm(int how, pid_t whose) {
    sigevent e{};
    e.sigev_notify = SIGEV_THREAD_ID;
    e.sigev_signo = SIGUSR1;
    e._sigev_un._tid = whose;
    const itimerspec each{{0, 500000}, {0, 500000}};
    timer_t t{};
    int raw = 0;
    f_owner_ex owner{F_OWNER_TID, whose};
    switch (how) {
    case 0:
        if (!timer_create(CLOCK_MONOTONIC, &e, &t)) timer_settime(t, 0, &each, nullptr);
        break;
    case 1:
        control(ends[0], F_SETOWN_EX, reinterpret_cast<unsigned long>(&owner));
        control(ends[0], F_SETSIG, SIGUSR1);
        control(ends[0], F_SETFL, O_ASYNC | O_NONBLOCK);
        break;
    case 3:
        if (!call(SYS_timer_create, CLOCK_MONOTONIC, reinterpret_cast<long>(&e), reinterpret_cast<long>(&raw)))
            syscall(SYS_timer_settime, raw, 0, &each, nullptr);
        break;
    case 4:  // to the program, and none comes
        e.sigev_notify = SIGEV_SIGNAL;
        timer_create(CLOCK_MONOTONIC, &e, &t);
        control(ends[0], F_GETFL, 0);
        call(SYS_gettid, 0, 0, 0);
    }
    armed = true;
}
int main(int argc, char **argv) {
    const int how = argc > 1 ? atoi(argv[1]) : 0;
    const bool late = argc > 2 && atoi(argv[2]);
    const char *const names[] = {"timer", "owner", "call", "timer's call", "program"};
    if (pipe(ends)) return 1;
    std::signal(SIGUSR1, on);
    const Thread producer;
    const pid_t mine = gettid();
    std::atomic<int> with{0};
    if (!late) arm(how, mine);
    std::thread third([&] {
        while (late && taken < 5000) usleep(10);
        if (late) arm(how, mine);
        while (!over) {
            if (how == 1 && write(ends[1], "x", 1) < 0) break;
            if (how == 2) call(SYS_tgkill, getpid(), mine, SIGUSR1);
            usleep(500);
        }
    });
    std::thread consumer([&] {
        for (int i = 0; i < 20000; ++i) {
            int v;
            while (!q.pop(v));
            const bool then = armed;
            ++turn;
            a += v;
            for (int k = 0; k < 100; ++k) __builtin_ia32_pause();
            b += v;
            ++turn;
            ++taken;
            if (i % 64 == 63 && then && (how != 2 || ticks)) with += !strcmp(Thread().name, producer.name);
        }
    });
    for (int i = 0; i < 20000; ++i)
        while (!q.push(i));
    consumer.join();
    over = true;
    third.join();
    printf("%s %ld torn %ld ticks %s, with the producer %s\n", names[how], a.load(), torn.load(), ticks > 3 ? "some" : "none", with ? "some" : "none");
}
