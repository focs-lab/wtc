// Floating point in a delegated section. The server has the rounding mode
// and the exception flags of the client that started it. A program that
// neither sets nor reads a thread's floating-point environment has one for
// all its threads, and its sections are delegated; the C standard gives no
// other program a meaning unless it is compiled to respect the environment
// (FENV_ACCESS, -frounding-math), which ClangIR marks on every operation.
// Refused: a section with an operation so marked, and one with any
// floating-point arithmetic in a program that names the environment.
//
// RUN: %clang -std=gnu11 -O1 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=PLAIN
// RUN: %clang -std=gnu11 -O1 -frounding-math -fclangir -emit-cir %s -o %t.strict.cir
// RUN: wtc-opt %t.strict.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=STRICT
// RUN: %clang -std=gnu11 -O1 -DSETS -fclangir -emit-cir %s -o %t.sets.cir
// RUN: wtc-opt %t.sets.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s --check-prefix=SETS
// RUN: echo fesetround > %t.names
// RUN: wtc-opt %t.cir --wtc-delegate-sections="mutex=lock named-elsewhere=%t.names defined-elsewhere=%t.names" -o /dev/null 2>&1 | FileCheck %s --check-prefix=LINKED

#include <fenv.h>
#include <pthread.h>

pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
double sum;
long count;

// PLAIN-DAG: delegated section add #1 on lock delegated
// STRICT-DAG: delegated section add #1 on lock not delegated: (a) depends on the thread that runs it: it computes in floating point under the thread's own rounding mode and exception flags (built with -frounding-math, strict exceptions or FENV_ACCESS)
// SETS-DAG: delegated section add #1 on lock not delegated: (a) depends on the thread that runs it: it computes in floating point, and the program sets or reads the floating-point environment of a thread (fesetround)
// LINKED-DAG: delegated section add #1 on lock not delegated: (a) depends on the thread that runs it: it computes in floating point, and the program sets or reads the floating-point environment of a thread (fesetround)
void add(double x) { pthread_mutex_lock(&lock); sum += x / 3; pthread_mutex_unlock(&lock); }

// A double that is only moved is not rounded.
// PLAIN-DAG: delegated section keep #1 on lock delegated
// STRICT-DAG: delegated section keep #1 on lock delegated
// SETS-DAG: delegated section keep #1 on lock delegated
void keep(double x) { pthread_mutex_lock(&lock); sum = x; ++count; pthread_mutex_unlock(&lock); }

int main(void) {
#ifdef SETS
    fesetround(FE_UPWARD);
#endif
    add(1);
    keep(2);
    return 0;
}
