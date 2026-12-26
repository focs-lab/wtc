// A signal is sent to the producer's thread while the consumer is in the midst
// of work of a second or two there, a loop that counts to something fixed and so
// is no wait to take it from. The call waits for as long as that takes.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500 handled 1

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <csignal>
#include <sys/syscall.h>
#include <unistd.h>
Ring<int, 64> q;
std::atomic<unsigned> turn{0};
std::atomic<int> handled{0};
std::atomic<bool> busy{false};
void on(int) {
    while (turn.load() & 1) {}
    ++handled;
}
int main() {
    std::signal(SIGUSR1, on);
    const pid_t mine = gettid();
    std::thread third([&] {
        while (!busy) usleep(1000);
        syscall(SYS_tgkill, getpid(), mine, SIGUSR1);
    });
    long s = 0;
    double x = 1;
    std::thread consumer([&] {
        for (int i = 0; i < 1000; ++i) {
            int v;
            while (!q.pop(v));
            ++turn;
            s += v;
            if (v == 500) {
                busy = true;
                for (long k = 0; k < 700000000; ++k) x = x * 1.0000001 + 0.5;
            }
            ++turn;
        }
    });
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    consumer.join();
    third.join();
    printf("%ld handled %d%s\n", s, handled.load(), x > 1 ? "" : "?");
}
