// The deferred push runs the element's own code, so a loop is batched only
// when that code keeps the rules the loop's own code keeps. A copy that
// waits for the consumer waits for an element the run holds back; one that
// throws leaves the loop with the run unpublished. The run's publishing
// moves and destroys the elements on the general-purpose queue, whichever
// way they were pushed. A trivial member, and one that only moves memory
// about, are no obstacle, nor is the copy constructor of an element pushed
// by rvalue that has a move constructor.
//
// RUN: %clangxx -std=c++17 -I%shim -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --wtc-batch-pushes -o /dev/null 2>&1 | FileCheck %s

#include "progress.hpp"
#include "queue.hpp"

#include <atomic>
#include <memory>
#include <utility>
#include <vector>

std::atomic<int> ack;
void elsewhere(int);

struct plain { int v[4]; };
struct counted { int v = 0; long copies = 0; counted() = default; counted(const counted& o) : v(o.v), copies(o.copies + 1) {} };
struct copy_waits { int v = 0; copy_waits() = default; copy_waits(const copy_waits& o) : v(o.v) { while (ack < v) {} } };
struct copy_throws { int v = 0; copy_throws() = default; copy_throws(const copy_throws& o) : v(o.v) { if (v == 5) throw v; } };
struct copy_calls { int v = 0; copy_calls() = default; copy_calls(const copy_calls& o) : v(o.v) { elsewhere(v); } };
struct move_waits { int v = 0; move_waits() = default; move_waits(const move_waits&) = default; move_waits(move_waits&& o) : v(o.v) { while (ack < v) {} } move_waits& operator=(const move_waits&) = default; };
struct dtor_waits { int v = 0; ~dtor_waits() { while (ack < v) {} } };
struct holds { long k = 0; copy_waits inner; };

wtc::queue<plain> q1; wtc::queue<counted> q2; wtc::queue<copy_waits> q3; wtc::queue<copy_throws> q4;
wtc::queue<copy_calls> q5; wtc::queue<move_waits> q6; wtc::queue<dtor_waits> q7; wtc::queue<holds> q8;
wtc::queue<std::unique_ptr<int>> q9; wtc::queue<std::vector<int>> q10;

// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: pushes in this loop batched
WTC_BATCH void push1(int n) { plain e{}; for (int i = 0; i < n; ++i) q1.push(e); }
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: pushes in this loop batched
WTC_BATCH void push2(int n) { counted e; for (int i = 0; i < n; ++i) q2.push(e); }
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: pushes in this loop not batched: the push runs the element's copy constructor, where {{.*}}it synchronises
WTC_BATCH void push3(int n) { copy_waits e; for (int i = 0; i < n; ++i) q3.push(e); }
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: pushes in this loop not batched: the push runs the element's copy constructor, where it may throw
WTC_BATCH void push4(int n) { copy_throws e; for (int i = 0; i < n; ++i) q4.push(e); }
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: pushes in this loop not batched: the push runs the element's copy constructor, where it calls elsewhere(int), which may throw
WTC_BATCH void push5(int n) { copy_calls e; for (int i = 0; i < n; ++i) q5.push(e); }
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: pushes in this loop not batched: the push runs the element's move constructor, where {{.*}}it synchronises
WTC_BATCH void push6(int n) { move_waits e; for (int i = 0; i < n; ++i) q6.push(e); }
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: pushes in this loop not batched: the push runs the element's destructor, where {{.*}}it synchronises
WTC_BATCH void push7(int n) { dtor_waits e; for (int i = 0; i < n; ++i) q7.push(e); }
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: pushes in this loop not batched: the push runs the element's copy constructor, where it calls copy_waits::copy_waits(copy_waits const&), where {{.*}}it synchronises
WTC_BATCH void push8(int n) { holds e; for (int i = 0; i < n; ++i) q8.push(e); }
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: pushes in this loop batched
WTC_BATCH void push9(std::unique_ptr<int>* from, int n) { for (int i = 0; i < n; ++i) q9.push(std::move(from[i])); }
// CHECK-DAG: [[@LINE+1]]:{{.*}} remark: wtc: pushes in this loop batched
WTC_BATCH void push10(std::vector<int>* from, int n) { for (int i = 0; i < n; ++i) q10.push(std::move(from[i])); }
