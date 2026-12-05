// wtc-cc builds a program whose signal handler blocks with a warning, and
// with --inferred-progress-errors fails it: the handler's requirement is
// the program's own, unstated, and the build asks for it to be held.
//
// RUN: %wtc_cc -std=c++17 -O1 %s -o %t 2>&1 | FileCheck %s --check-prefix=WARN
// RUN: rm -f %t.strict
// RUN: not %wtc_cc --inferred-progress-errors -std=c++17 -O1 %s -o %t.strict 2>&1 | FileCheck %s --check-prefix=ERR
// RUN: test ! -e %t.strict
//
// WARN: warning: wtc: on_term(int) is a signal handler, installed by signal, so it must be async-signal-safe, but it can block
// WARN: note: which waits in the threading library (pthread_mutex_lock)
// ERR: error: wtc: on_term(int) is a signal handler, installed by signal, so it must be async-signal-safe, but it can block

#include <csignal>
#include <pthread.h>

pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
long lines = 0;

void on_term(int) {
    pthread_mutex_lock(&log_mutex);
    ++lines;
    pthread_mutex_unlock(&log_mutex);
}

int main() {
    signal(SIGTERM, on_term);
    return lines == 0 ? 0 : 1;
}
