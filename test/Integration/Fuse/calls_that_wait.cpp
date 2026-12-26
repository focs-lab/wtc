// Calls that wait in the kernel for what the producer does after its push. On
// the producer's thread that would never come: the consumer makes them on its
// own.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -D_FILE_OFFSET_BITS=64 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: bash -c 'for call in 0 1 2 3 4 5 6 7 8 9; do timeout 60 %t.exe $call || exit 1; done' | FileCheck %s --check-prefix=OUT
//
// CHECK-DAG: fuse: fcntl64 may wait; a consumer that comes to it goes to its own thread first
// CHECK-DAG: fuse: the consumer runs on its producer's thread
// OUT-COUNT-10: 4950

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <atomic>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <spawn.h>
#include <string>
#include <sys/eventfd.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
Ring<int, 256> q;
int way, mine, its, sems, msgs, event, lines[2];
FILE *in;
std::ifstream stream;
std::string fifo;
std::atomic<int> opened{0};
struct Fold : std::char_traits<char> {};  // so its streams are this file's own
struct Message {
    long type;
    char text;
};
void lockFile(int d, int kind, int how) {
    struct flock l{};
    l.l_type = kind;
    l.l_whence = SEEK_SET;
    if (fcntl(d, how, &l)) std::abort();
}
// The producer: before its push, and after it.
void before() {
    if (way == 0) lockFile(its, F_WRLCK, F_OFD_SETLKW);
}
void after() {
    sembuf up{0, 1, 0};
    Message m{1, 'x'};
    switch (way) {
    case 0: lockFile(its, F_UNLCK, F_OFD_SETLK); break;
    case 1: semop(sems, &up, 1); break;
    case 2: msgsnd(msgs, &m, 1, 0); break;
    case 3: eventfd_write(event, 1); break;
    case 4: case 5: case 6: if (write(lines[1], "x\n", 2) != 2) std::abort(); break;
    case 7: case 8: case 9: {
        // Each opening of the one end has one of the other's.
        static int n = 0;
        close(open(fifo.c_str(), O_WRONLY));
        for (++n; opened < n;) usleep(10);
    }
    }
}
void wait() {
    sembuf down{0, -1, 0};
    Message m;
    eventfd_t n;
    char line[8];
    switch (way) {
    case 0: lockFile(mine, F_WRLCK, F_OFD_SETLKW), lockFile(mine, F_UNLCK, F_OFD_SETLK); break;
    case 1: semop(sems, &down, 1); break;
    case 2: if (msgrcv(msgs, &m, 1, 0, 0) < 0) std::abort(); break;
    case 3: eventfd_read(event, &n); break;
    case 4: if (!fgets(line, sizeof line, in)) std::abort(); break;
    case 5: if (fscanf(in, "%7s", line) != 1) std::abort(); break;
    case 6: if (stream.rdbuf()->sbumpc() != 'x' || stream.rdbuf()->sbumpc() != '\n') std::abort(); break;
    case 7: std::ifstream{fifo}; ++opened; break;
    case 8: {
        // It returns when the child has opened its files.
        char *none[] = {nullptr}, *args[] = {const_cast<char *>("true"), nullptr};
        posix_spawn_file_actions_t a;
        posix_spawn_file_actions_init(&a);
        posix_spawn_file_actions_addopen(&a, 0, fifo.c_str(), O_RDONLY, 0);
        pid_t child;
        if (posix_spawn(&child, "/bin/true", &a, nullptr, args, none)) std::abort();
        waitpid(child, nullptr, 0);
        ++opened;
        posix_spawn_file_actions_destroy(&a);
        break;
    }
    case 9: std::basic_ifstream<char, Fold>{fifo}; ++opened; break;
    }
}
int main(int, char **argv) {
    way = std::atoi(argv[1]);
    FILE *f = tmpfile();
    its = fileno(f);
    mine = open(("/proc/self/fd/" + std::to_string(its)).c_str(), O_RDWR);
    sems = semget(IPC_PRIVATE, 1, 0600);
    msgs = msgget(IPC_PRIVATE, 0600);
    event = eventfd(0, EFD_SEMAPHORE);
    if (mine < 0 || pipe(lines)) return 1;
    in = fdopen(lines[0], "r");
    if (way == 6) stream.open("/proc/self/fd/" + std::to_string(lines[0]));
    fifo = "/tmp/wtc-fifo-" + std::to_string(getpid());
    if (way >= 7 && mkfifo(fifo.c_str(), 0600)) return 1;
    long s = 0;
    std::thread consumer([&] {
        for (int i = 0; i < 100; ++i) {
            int v;
            while (!q.pop(v));
            wait();
            s += v;
        }
    });
    for (int i = 0; i < 100; ++i) {
        before();
        while (!q.push(i));
        after();
        usleep(100);
    }
    consumer.join();
    semctl(sems, 0, IPC_RMID);
    msgctl(msgs, IPC_RMID, nullptr);
    unlink(fifo.c_str());
    printf("%ld\n", s);
}
