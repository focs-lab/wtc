// Two files with a type of one name each in an unnamed namespace: linking
// marks the functions of the second, and a push by rvalue was no longer told
// from one by const reference. The element was copied, and the program still
// had it after the push.
//
// RUN: %wtc_cc -O0 %S/Inputs/namesake.cpp %s -o %t.O0.exe
// RUN: %t.O0.exe
// RUN: %wtc_cc -O2 %S/Inputs/namesake.cpp %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
//
// CHECK: specialised: constructor tag rewritten to spsc
// CHECK: specialised: constructor tag rewritten to spsc

#include "queue.hpp"
#include "thread.hpp"

#include <memory>
#include <utility>

namespace {
struct job { std::shared_ptr<long> v; };
wtc::queue<job> q;
long kept = 0, sum = 0;

void produce() {
    for (long i = 1; i <= 100; ++i) {
        job j{std::make_shared<long>(i)};
        q.push(std::move(j));
        kept += j.v != nullptr;
    }
}
void consume() {
    job j;
    for (int n = 0; n < 100;)
        if (q.try_pop(j)) ++n, sum += *j.v;
}
}

long first_file();

int main() {
    std::thread a = wtc::spawn(produce), b = wtc::spawn(consume);
    a.join();
    b.join();
    return first_file() == 1 && sum == 5050 && kept == 0 ? 0 : 1;
}
