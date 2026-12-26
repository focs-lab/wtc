// A virtual call that returns an object through memory: the return slot is
// the first argument and the object the second. Read as the object, the slot
// hid every target, or, where what is returned is itself of a class with
// virtual functions, all but the base's own (add) or named another class's
// (take): a section was delegated that takes a lock for good.
//
// RUN: %clangxx -std=c++17 -O1 -fno-exceptions -fno-rtti -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-delegate-sections=mutex=lock -o /dev/null 2>&1 | FileCheck %s

#include <pthread.h>

pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
pthread_rwlock_t table = PTHREAD_RWLOCK_INITIALIZER;
static long total;

struct Shape {
    virtual Shape grown(long by) const { Shape s; s.side = side + by; return s; }
    long side = 0, more[3] = {};
};
struct Locked : Shape {
    Shape grown(long) const override { pthread_rwlock_wrlock(&table); return *this; }
};
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: delegated section add #1 on lock not delegated: (c) a call through a pointer may take or let go a lock (Locked::grown)
void add(long x, Shape *s) { pthread_mutex_lock(&lock); total += s->grown(x).side; pthread_mutex_unlock(&lock); }

struct Source;
struct Quote {
    virtual void from(Source *) { ++total; }
    long v[4] = {};
};
struct Source { virtual Quote quote() = 0; };
struct Remote : Source { Quote quote() override { pthread_rwlock_wrlock(&table); return {}; } };
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: delegated section take #1 on lock not delegated: (c) a call through a pointer may take or let go a lock (Remote::quote)
void take(Source *s) { pthread_mutex_lock(&lock); total += s->quote().v[0]; pthread_mutex_unlock(&lock); }

struct Level { long v[4]; };
struct Book { virtual Level best() = 0; };
struct Counted : Book { Level best() override { return {{++total, 0, 0, 0}}; } };
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: delegated section look #1 on lock delegated
void look(Book *b) { pthread_mutex_lock(&lock); total += b->best().v[0]; pthread_mutex_unlock(&lock); }

int main() {
    Shape s;
    Locked l;
    Quote q;
    Remote r;
    Counted c;
    add(1, &s);
    add(2, &l);
    q.from(&r);
    take(&r);
    look(&c);
}
