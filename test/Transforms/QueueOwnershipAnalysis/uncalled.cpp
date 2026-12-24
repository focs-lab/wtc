// What keeps a function that no call names alive. In a whole program one
// that nothing live refers to never runs (DEAD), whatever it refers to
// itself: a chain of such functions, one that starts a thread, one that
// calls itself. A reference that is no call keeps it: a vtable, a table of
// pointers, an alias somebody calls, __attribute__((used)), a section of
// its own, where a linker script or another tool finds it, and a
// destructor function (LIVE, one queue for each).
//
// RUN: %clangxx -std=c++17 -I%shim -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: remark: wtc: queue @dead: spsc (producers: 1, consumers: 1)
// CHECK-DAG: remark: wtc: queue @by_vtable: mpsc (producers: many, consumers: 1)
// CHECK-DAG: remark: wtc: queue @by_table: mpsc (producers: many, consumers: 1)
// CHECK-DAG: remark: wtc: queue @by_alias: mpsc (producers: many, consumers: 1)
// CHECK-DAG: remark: wtc: queue @by_used: mpsc (producers: many, consumers: 1)
// CHECK-DAG: remark: wtc: queue @by_section: mpsc (producers: many, consumers: 1)
// CHECK-DAG: remark: wtc: queue @by_destructor: mpsc (producers: many, consumers: 1)

#include "queue.hpp"
#include "thread.hpp"

wtc::queue<int> dead, by_vtable, by_table, by_alias, by_used, by_section, by_destructor;

// Nobody calls start_more, which alone calls the rest.
void push_more() { dead.push(1); }
void again(int n) { dead.push(n); if (n) again(n - 1); }
void start_more() { wtc::spawn(push_more).join(); again(3); }

struct Base { virtual void act() = 0; virtual ~Base() = default; };
struct Derived : Base { void act() override; };
void Derived::act() { by_vtable.push(1); }
Base* object;
int kind;

void handler() { by_table.push(1); }
extern void (*const handlers[])();
void (*const handlers[])() = {handler};

extern "C" void aliased() { by_alias.push(1); }
extern "C" void other_name() __attribute__((alias("aliased")));

__attribute__((used)) void kept() { by_used.push(1); }
__attribute__((section("hooks"))) void hook() { by_section.push(1); }
__attribute__((destructor)) void at_exit() { by_destructor.push(1); }

void producer() {
    dead.push(1);
    by_vtable.push(1);
    by_table.push(1);
    by_alias.push(1);
    by_used.push(1);
    by_section.push(1);
    by_destructor.push(1);
}

int main() {
    if (kind) object = new Derived;
    if (object) object->act();
    if (kind) handlers[kind - 1]();
    auto t = wtc::spawn(producer);
    auto u = wtc::spawn(other_name);
    dead.try_pop();
    by_vtable.try_pop();
    by_table.try_pop();
    by_alias.try_pop();
    by_used.try_pop();
    by_section.try_pop();
    by_destructor.try_pop();
    t.join();
    u.join();
}
