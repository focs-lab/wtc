// A virtual destructor defined out of line: its slot of the vtable names an
// alias (D1 of D2), and what runs is the aliasee.
//
// RUN: %clangxx -std=c++17 -O1 -fno-exceptions -fno-rtti -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s

#include <new>
#include <pthread.h>

pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static long total;

struct Step { virtual ~Step() {} };
struct Count : Step { ~Count() override; };
Count::~Count() { ++total; }

// CHECK: [[@LINE+1]]:{{.*}} remark: wtc: delegated section end #1 on lock delegated
void end(Step *s) { pthread_mutex_lock(&lock); s->~Step(); pthread_mutex_unlock(&lock); }

int main() {
    alignas(Count) static char at[sizeof(Count)];
    end(new (at) Count);
}
