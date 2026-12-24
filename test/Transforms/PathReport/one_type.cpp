// Two threads started with functions of one type run one function of the
// library's, which calls what it was handed. Taken for one entry point they
// were one thread, and the report said nobody else names what they share.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --wtc-path-report=root=work -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: path: the global done written here: other threads' code reads it
// CHECK-DAG: note: read by watch
// CHECK-DAG: note: runs on the thread of work

#include <atomic>
#include <thread>

std::atomic<long> done;
long seen;

void work() { for (int i = 0; i < 100; ++i) done.store(i); }
void watch() { for (int i = 0; i < 100; ++i) seen += done.load(); }

int main() {
    std::thread a(work), b(watch);
    a.join();
    b.join();
}
