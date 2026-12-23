// A write barrier by page protection: the first write to a page faults, the
// SIGSEGV handler notes the page as dirty and opens it, and the write is
// made again. The writes are in delegated sections, so the fault is the
// server's, and so is the handler's run: the server blocks every signal
// but those a section can raise by a fault.
//
// RUN: %wtc_cc -O1 %s -o %t.plain.exe
// RUN: %t.plain.exe | FileCheck %s
// RUN: %wtc_cc -O1 --delegate lock %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: env WTC_DELEGATE_REPORT=1 WTC_DELEGATE_MODE=always %t.exe 2>&1 | FileCheck %s --check-prefixes=CHECK,SERVED
//
// BUILD: remark: wtc: delegated section put #1 on lock delegated
// CHECK: value 7, dirty pages 4
// SERVED: wtc-delegate: server 0 ran 8 sections
// SERVED: wtc-delegate: clients: 8 sections, free=0 contended=0 delegated=8

#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <sys/mman.h>

enum { kPages = 4, kPage = 4096 };
pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char *heap;
static volatile sig_atomic_t dirty;

static void on_fault(int s, siginfo_t *i, void *c) {
    (void)s;
    (void)c;
    char *page = heap + ((char *)i->si_addr - heap) / kPage * kPage;
    ++dirty;
    mprotect(page, kPage, PROT_READ | PROT_WRITE);
}

void put(int page, char v) {
    pthread_mutex_lock(&lock);
    heap[page * kPage] = v;
    pthread_mutex_unlock(&lock);
}

int main(void) {
    heap = mmap(0, kPages * kPage, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    struct sigaction sa = {0};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, 0);
    for (int i = 0; i < 2 * kPages; ++i) put(i % kPages, i);
    printf("value %d, dirty pages %d\n", heap[3 * kPage], (int)dirty);
    fflush(stdout);
    return 0;
}
