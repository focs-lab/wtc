// A program that handles a fault by jumping out of the handler: in a
// delegated section the handler runs on the server, and the frame it jumps
// to is the client's. None of its sections is delegated, whichever way the
// handler is installed: sigaction; signal, which glibc's header renames
// with -std=c11; either through a pointer, a table, or a function that is
// handed the signal; the system call; or a library's own function, which
// is handed the one that jumps. A handler that returns runs on the server
// as well (test/Integration/Delegate/fault.c), and neither jumps without a
// handler nor a handler of another signal are a section's concern.
//
// RUN: %clang -std=gnu11 -O1 -DJUMPS -DINSTALL="sigaction(SIGSEGV, &sa, 0)" -fclangir -emit-cir %s -o %t.1.cir
// RUN: wtc-opt %t.1.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=BOTH -DBY=sigaction
// RUN: %clang -std=gnu11 -O1 -DJUMPS -DINSTALL="signal(SIGBUS, on_fault)" -fclangir -emit-cir %s -o %t.2.cir
// RUN: wtc-opt %t.2.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=BOTH -DBY=signal
// RUN: %clang -std=c11 -O1 -DJUMPS -DINSTALL="signal(SIGSEGV, on_fault)" -fclangir -emit-cir %s -o %t.3.cir
// RUN: wtc-opt %t.3.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=STRICT
// RUN: %clang -std=gnu11 -O1 -DJUMPS -DINSTALL="through(signal)" -fclangir -emit-cir %s -o %t.4.cir
// RUN: wtc-opt %t.4.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=BOTH -DBY=signal
// RUN: %clang -std=gnu11 -O1 -DJUMPS -DTABLE -DINSTALL="calls.install(SIGSEGV, &sa, 0)" -fclangir -emit-cir %s -o %t.table.cir
// RUN: wtc-opt %t.table.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=BOTH -DBY=sigaction
// RUN: %clang -std=gnu11 -O1 -DJUMPS -DHANDLE -DINSTALL="handle(SIGSEGV)" -fclangir -emit-cir %s -o %t.5.cir
// RUN: wtc-opt %t.5.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=BOTH -DBY=signal
// RUN: %clang -std=gnu11 -O1 -DJUMPS -DINSTALL="library_install(on_fault)" -fclangir -emit-cir %s -o %t.6.cir
// RUN: wtc-opt %t.6.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=BOTH -DBY=library_install
// RUN: %clang -std=gnu11 -O1 -DJUMPS -DINSTALL="syscall(SYS_rt_sigaction, SIGSEGV, &sa, 0, 8)" -fclangir -emit-cir %s -o %t.7.cir
// RUN: wtc-opt %t.7.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=BOTH -DBY=syscall
//
// RUN: %clang -std=gnu11 -O1 -DINSTALL="sigaction(SIGSEGV, &sa, 0)" -fclangir -emit-cir %s -o %t.8.cir
// RUN: wtc-opt %t.8.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: %clang -std=gnu11 -O1 -DJUMPS -DINSTALL="on_fault(0)" -fclangir -emit-cir %s -o %t.9.cir
// RUN: wtc-opt %t.9.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: %clang -std=gnu11 -O1 -DJUMPS -DINSTALL="signal(SIGTERM, on_fault)" -fclangir -emit-cir %s -o %t.10.cir
// RUN: wtc-opt %t.10.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=ONE
//
// BOTH: delegated section put #1 on lock not delegated: the program handles a signal a section may raise by a fault ([[BY]]) and jumps out of functions ({{[_a-z]*longjmp}}): on the server a jump out of the handler would go to a frame of another thread's
// STRICT: delegated section put #1 on lock not delegated: the program handles a signal a section may raise by a fault ({{[_a-z]*signal}}) and jumps
// ONE: delegated section put #1 on lock delegated

#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static jmp_buf out;
static char *page;

static void on_fault(int s) {
    (void)s;
#ifdef JUMPS
    longjmp(out, 1);
#endif
}
#ifdef HANDLE
void handle(int s) { signal(s, on_fault); }
#endif
#if __STDC_VERSION__ && !defined(__STRICT_ANSI__)
struct sigaction sa = {.sa_handler = on_fault};
extern void library_install(void (*)(int));
void through(void (*(*install)(int, void (*)(int)))(int)) { install(SIGSEGV, on_fault); }
#ifdef TABLE
struct { int (*install)(int, const struct sigaction *, struct sigaction *); } calls = {sigaction};
#endif
#endif

void put(char v) { pthread_mutex_lock(&lock); page[0] = v; pthread_mutex_unlock(&lock); }

int main(void) {
    INSTALL;
    put(1);
    return 0;
}
