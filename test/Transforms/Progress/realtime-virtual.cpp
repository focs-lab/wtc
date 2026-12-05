// A thread that raises its own priority inside a virtual member keeps its
// requirement at that member. The requirements follow virtual calls by
// the class hierarchy of the module going down only: the callers by
// which a real-time root is placed are the calls known to be made, so
// the call through Task* in worker, which the hierarchy resolves to
// RtTask::run, does not move the root up to worker, past the function
// that raises the priority, and the mutex below is still reported. When
// main runs another class's run() through the same slot
// (-DMAIN_RUNS_OTHER), main is not taken for a real-time thread either.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress --mlir-print-op-on-diagnostic=false -o /dev/null 2>&1 | FileCheck %s --implicit-check-not="real-time priority"
// RUN: %clangxx -std=c++17 -fclangir -emit-cir -DMAIN_RUNS_OTHER %s -o %t.other.cir
// RUN: wtc-opt %t.other.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress --mlir-print-op-on-diagnostic=false -o /dev/null 2>&1 | FileCheck %s --implicit-check-not="real-time priority"
//
// CHECK: warning: wtc: RtTask::run() is a thread at real-time priority (SCHED_FIFO, pthread_setschedparam), so it must be wait-free but for waits for data, but it can block
// CHECK: note: which waits in the threading library (pthread_mutex_lock)

#include <pthread.h>
#include <sched.h>

pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
long counter = 0;

struct Task {
    virtual ~Task() = default;
    virtual void run() = 0;
};
struct RtTask : Task {
    void run() override {
        sched_param p{};
        p.sched_priority = 10;
        pthread_setschedparam(pthread_self(), SCHED_FIFO, &p);
        pthread_mutex_lock(&m);
        ++counter;
        pthread_mutex_unlock(&m);
    }
};

RtTask rt;
Task *task = &rt;

#ifdef MAIN_RUNS_OTHER
// main runs a task of its own, of another class, at normal priority.
struct NormalTask : Task {
    void run() override { ++counter; }
};
NormalTask normal;
Task *own = &normal;
#endif

void *worker(void *) {
    task->run();
    return nullptr;
}

int main() {
    pthread_t t;
    pthread_create(&t, nullptr, worker, nullptr);
    pthread_join(t, nullptr);
#ifdef MAIN_RUNS_OTHER
    own->run();
#endif
}
