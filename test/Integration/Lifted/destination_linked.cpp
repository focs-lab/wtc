// A function that pops into its parameter, called here with a local, and by
// a file linked with this one, that names no class of the queue's, with a
// variable its own threads share. The calls here do not say whose the
// object is, and the queue does not lift.
//
// RUN: %clangxx -std=c++17 -O1 -DOTHER -c %s -o %t.other.o
// RUN: %wtc_cc --lift -std=c++17 -O1 %s %t.other.o -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: locked queue q_ in Q not lifted: (c) {{.*}}take{{.*}} has an element put into
// OUT: 3 1

#include <cstdio>
#include <string>

void take(std::string& s);
int other();

#if defined(OTHER)
std::string shared;
int other() {
    take(shared);
    return static_cast<int>(shared.size());
}
#else
#include <mutex>
#include <queue>

class Q {
    std::queue<std::string> q_;
    std::mutex m_;

public:
    void push(std::string v) { std::lock_guard<std::mutex> l(m_); q_.push(std::move(v)); }
    bool try_pop(std::string& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }
};

static Q q;
void take(std::string& s) { q.try_pop(s); }

int main() {
    q.push("one");
    q.push("2");
    const int n = other();
    std::string mine;
    take(mine);
    std::printf("%d %zu\n", n, mine.size());
}
#endif
