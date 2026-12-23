/* With -std=c11 glibc's header makes signal() a call of __sysv_signal: the
 * handler is one all the same.
 *
 * RUN: %clang -std=c11 -fclangir -emit-cir %s -o %t.cir
 * RUN: wtc-opt %t.cir --wtc-check-progress -o /dev/null 2>&1 | FileCheck %s
 *
 * CHECK: warning: wtc: on_term is a signal handler, installed by signal, so it must be async-signal-safe, but it can block
 */

#include <signal.h>
#include <stdlib.h>

static void on_term(int s) { free(malloc((unsigned)s)); }

int main(void) { signal(SIGTERM, on_term); return 0; }
