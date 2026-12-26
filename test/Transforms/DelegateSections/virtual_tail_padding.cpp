// A class whose member lies in its base's tail padding: the base is laid out
// in it as a record of its own, "Step.base", and it derives from Step all the
// same. Its override was not among the targets, and the section, which takes
// a lock for good, was delegated.
//
// RUN: %clangxx -std=c++17 -O1 -fno-exceptions -fno-rtti -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s

#include <pthread.h>

pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
pthread_rwlock_t table = PTHREAD_RWLOCK_INITIALIZER;
static long total;

struct Step {
    virtual void run() { ++total; }
    int n = 0;
};
struct TakeTable : Step {
    void run() override { pthread_rwlock_wrlock(&table); }
    int more = 0;
};

// CHECK: [[@LINE+1]]:{{.*}} remark: wtc: delegated section add #1 on lock not delegated: (c) a call through a pointer may take or let go a lock (TakeTable::run)
void add(Step *then) { pthread_mutex_lock(&lock); then->run(); pthread_mutex_unlock(&lock); }

int main() {
    Step s;
    TakeTable t;
    add(&s);
    add(&t);
}
