// (c) The mutex guards where a pop puts the element, too. The original
// wrote it inside the critical section, so several consumers may pop into
// one variable, and a thread that a later operation tells of the pop may
// read it; the substitute writes it with no lock. So the destination of
// every pop is the calling thread's own: a local whose address no other
// thread has when the pop runs. The twin without the fault lifts.
//
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir %s -o %t.own.cir
// RUN: wtc-opt %t.own.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=OWN
// RUN: %clangxx -std=c++17 -O0 -fclangir -emit-cir %s -o %t.own0.cir
// RUN: wtc-opt %t.own0.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=OWN
// OWN-DAG: locked queue q_ in Q<int> lifts
// OWN-DAG: locked queue q_ in Q<std::__cxx11::basic_string{{.*}} lifts
//
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DGLOBAL %s -o %t.1.cir
// RUN: wtc-opt %t.1.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DCAPTURED %s -o %t.2.cir
// RUN: wtc-opt %t.2.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DHEAP %s -o %t.3.cir
// RUN: wtc-opt %t.3.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DBEFORE %s -o %t.4.cir
// RUN: wtc-opt %t.4.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DAGAIN %s -o %t.5.cir
// RUN: wtc-opt %t.5.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DWRAPPED %s -o %t.6.cir
// RUN: wtc-opt %t.6.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DRETURNED %s -o %t.7.cir
// RUN: wtc-opt %t.7.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DELEMENT %s -o %t.8.cir
// RUN: wtc-opt %t.8.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DTWICE %s -o %t.9.cir
// RUN: wtc-opt %t.9.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DTWO_NAMES %s -o %t.10.cir
// RUN: wtc-opt %t.10.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DCALLBACK %s -o %t.11.cir
// RUN: wtc-opt %t.11.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DSIBLING %s -o %t.12.cir
// RUN: wtc-opt %t.12.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DPRINTED %s -o %t.13.cir
// RUN: wtc-opt %t.13.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DJUMP %s -o %t.14.cir
// RUN: wtc-opt %t.14.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DLONGJMP %s -o %t.15.cir
// RUN: wtc-opt %t.15.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DEMPLACED %s -o %t.16.cir
// RUN: wtc-opt %t.16.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DBITS %s -o %t.17.cir
// RUN: wtc-opt %t.17.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DPOINTEE %s -o %t.18.cir
// RUN: wtc-opt %t.18.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DREFERENCED %s -o %t.19.cir
// RUN: wtc-opt %t.19.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DAPPENDED %s -o %t.20.cir
// RUN: wtc-opt %t.20.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DCONTEXT %s -o %t.21.cir
// RUN: wtc-opt %t.21.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DCHILD %s -o %t.22.cir
// RUN: wtc-opt %t.22.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DDOWNCAST %s -o %t.23.cir
// RUN: wtc-opt %t.23.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DALLOCATOR %s -o %t.24.cir
// RUN: wtc-opt %t.24.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DUNION_PLACED %s -o %t.25.cir
// RUN: wtc-opt %t.25.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %clangxx -std=c++17 -O1 -Xclang -disable-llvm-passes -fclangir -emit-cir -DTAGGED %s -o %t.26.cir
// RUN: wtc-opt %t.26.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// CHECK: locked queue q_ in Q<{{.*}} not lifted: (c) {{.*}} has an element put into {{.*}}, which another thread may reach ({{.*}}): the original wrote it with the mutex held

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <setjmp.h>
#include <string>
#include <thread>
#include <ucontext.h>
#include <vector>

template <class T>
class Q {
    std::queue<T> q_;
    std::mutex m_;
    std::condition_variable cv_;

public:
    void push(T v) {
        { std::lock_guard<std::mutex> l(m_); q_.push(std::move(v)); }
        cv_.notify_one();
    }
    void pop(T& out) {
        std::unique_lock<std::mutex> l(m_);
        while (q_.empty()) cv_.wait(l);
        out = std::move(q_.front());
        q_.pop();
    }
};

Q<int> ints;
Q<std::string> strings;
std::atomic<std::string*> seen;
std::atomic<int*> seenInt;
std::atomic<long> sum;

// Hands the address of a string to whoever reads `seen`.
void publish(std::string& s) { seen = &s; }
std::string& same(std::string& s) { return s; }
std::size_t length(const std::string& s) { return s.size(); }
// A pop through a function of the program's.
void next(std::string& s) { strings.pop(s); }

// Two names of one string: handed on by one, popped into by the other.
void both(std::string& in, std::string& out) {
    publish(in);
    strings.pop(out);
}
std::function<void(std::string&)> callback = [](std::string& s) { publish(s); };
struct Cursor {
    std::string current;
    std::string* view = &current;
};
struct View {
    std::string* of;
    View(std::string& s) : of(&s) {}
};
std::vector<View> views;
std::map<int, std::reference_wrapper<const std::string>> kept;
// Built from its parent, whose address it keeps, unless copied.
struct Task {
    Task* parent = nullptr;
    int id = 0;
    Task() = default;
    Task(Task& p, int i) : parent(&p), id(i) {}
};
Q<Task> tasks;
std::vector<Task> children;
struct Named : std::string {
    std::string* self = nullptr;
};
Named named;
// An allocator of the program's, which may look at what it copies.
template <class T>
struct Watching : std::allocator<T> {
    template <class U> struct rebind { using other = Watching<U>; };
    template <class U> void construct(U* p, const U& v) { publish(const_cast<U&>(v)); ::new (static_cast<void*>(p)) U(v); }
};
std::vector<std::string, Watching<std::string>> watched;
struct Held {
    long pad;
    std::string text;
};
union Slot {
    Slot* next;
    Held held;
    Slot() {}
    ~Slot() {}
};
long arena[64];
std::atomic<std::uintptr_t> marked;
struct Node {
    Node* next = nullptr;
    std::string text;
} head;
char text[32];
std::atomic<std::uintptr_t> bits;
// What a worker does with an element, over and over.
struct Handler {
    virtual void handle(const std::string& s) = 0;
    virtual ~Handler() = default;
};
struct Sum : Handler {
    void handle(const std::string& s) override { sum += s.size(); }
};
Handler* handler = new Sum;
void (*function)(const std::string&) = [](const std::string& s) { sum += s.size(); };
std::map<std::string, int> counts;
std::map<std::size_t, std::string> lengths;
std::vector<std::string> all;

void consumer() {
#if defined(TWICE)
    // Asked twice of one function, before the pop and after it.
    std::string s;
    publish(s);
    strings.pop(s);
    publish(s);
#elif defined(TWO_NAMES)
    std::string s;
    both(s, s);
#elif defined(CALLBACK)
    std::string s;
    callback(s);
    strings.pop(s);
#elif defined(SIBLING)
    // A pointer to the element in another member of the same local.
    Cursor c;
    publish(*c.view);
    strings.pop(c.current);
#elif defined(PRINTED)
    std::string s;
    std::snprintf(text, sizeof text, "%p", static_cast<void*>(&s));
    strings.pop(s);
#elif defined(JUMP)
    int n = 0, turns = 0;
    void* where = &&again;
again:
    ints.pop(n);
    seenInt = &n;
    if (++turns < 3) goto *where;
#elif defined(LONGJMP)
    std::string s;
    jmp_buf env;
    volatile int turns = 0;
    setjmp(env);
    strings.pop(s);
    publish(s);
    if (++turns < 3) longjmp(env, 1);
#elif defined(EMPLACED)
    std::string s;
    views.emplace_back(s);
    strings.pop(s);
#elif defined(BITS)
    // Rebuilt by whoever reads `bits`, a bit at a time.
    std::string s;
    std::uintptr_t from = reinterpret_cast<std::uintptr_t>(&s), to = 0;
    for (int i = 0; i < 64; ++i)
        if (from >> i & 1) to |= std::uintptr_t(1) << i;
    bits = to;
    strings.pop(s);
#elif defined(REFERENCED)
    // A container that keeps a reference to what it is given.
    std::string s;
    kept.emplace(1, s);
    strings.pop(s);
#elif defined(APPENDED)
    // Linked to the end of a list all can walk: one slot holds a pointer to
    // the shared node, then one to this.
    Node n, *tail = &head;
    tail->next = &n;
    tail = &n;
    strings.pop(tail->text);
#elif defined(CONTEXT)
    std::string s;
    ucontext_t here;
    volatile int turns = 0;
    getcontext(&here);
    strings.pop(s);
    publish(s);
    if (++turns < 3) setcontext(&here);
#elif defined(CHILD)
    Task t;
    tasks.push(Task());
    children.emplace_back(t, 5);
    tasks.pop(t);
#elif defined(DOWNCAST)
    // Beside the element, not in it.
    std::string& s = named;
    static_cast<Named&>(s).self = &s;
    strings.pop(s);
#elif defined(ALLOCATOR)
    std::string s;
    watched.push_back(s);
    strings.pop(s);
#elif defined(UNION_PLACED)
    // Made in raw storage by way of a union.
    Slot* slot = new (arena) Slot;
    new (&slot->held.text) std::string;
    strings.pop(slot->held.text);
#elif defined(TAGGED)
    // Behind a header, its address kept with a mark in the low bit.
    long* header = static_cast<long*>(std::malloc(sizeof(long) * 2 + sizeof(Held)));
    Held* h = new (header + 2) Held;
    marked = reinterpret_cast<std::uintptr_t>(h) | 1;
    strings.pop(reinterpret_cast<Held*>(marked.load() & ~std::uintptr_t(1))->text);
#elif defined(BEFORE)
    // Another thread has the address when the pop runs.
    std::string s;
    publish(s);
    strings.pop(s);
#elif defined(AGAIN)
    // Handed on after the first pop, and so before the second.
    std::string s;
    for (int i = 0; i < 4; ++i) {
        strings.pop(s);
        publish(s);
    }
#elif defined(WRAPPED)
    std::string s;
    publish(s);
    next(s);
#elif defined(RETURNED)
    std::string s;
    publish(same(s));
    strings.pop(s);
#else
    // The thread's own: read by a function, popped into through one, and
    // handed on once the element is in, a new string at every turn.
    for (int i = 0; i < 4; ++i) {
        std::string s;
        sum += length(s);
        if (i & 1) strings.pop(s);
        else next(s);
        publish(s);
    }
    // One string for all the turns, read and copied in the usual ways.
    std::string x;
    for (int i = 0; i < 4; ++i) {
        strings.pop(x);
        handler->handle(x);
        function(x);
        std::cout << x << x.c_str();
        std::printf("%s", x.c_str());
        for (char c : x) sum += c;
        ++counts[x];
        all.push_back(x + "!");
        all.push_back(x);
        lengths.emplace(x.size(), x);
    }
#endif
    int v = 0;
    ints.pop(v);
    sum += v;
}

#if defined(GLOBAL)
std::string last;
#endif

int main() {
#if defined(CAPTURED)
    // One variable for two consumers.
    std::string last;
    std::thread a([&] { strings.pop(last); });
    std::thread b([&] { strings.pop(last); });
    a.join();
    b.join();
#elif defined(GLOBAL)
    std::thread a([] { strings.pop(last); });
    a.join();
#elif defined(HEAP)
    auto last = std::make_unique<std::string>();
    std::thread a([p = last.get()] { strings.pop(*p); });
    a.join();
#elif defined(ELEMENT)
    // The address goes to another thread through a queue.
    static Q<std::string*> pointers;
    std::string last;
    pointers.push(&last);
    std::thread a([] { std::string* p = nullptr; pointers.pop(p); strings.pop(*p); });
    a.join();
#endif
#if defined(BITS)
    sum += reinterpret_cast<std::string*>(bits.load())->size();
#elif defined(POINTEE)
    // The address is the element, pushed by value.
    static Q<Node*> nodes;
    auto mine = std::make_unique<Node>();
    nodes.push(mine.get());
    std::thread a([] { Node* n = nullptr; nodes.pop(n); sum += n->text.size(); });
    strings.pop(mine->text);
    a.join();
#endif
    std::thread c(consumer);
    for (int i = 0; i < 8; ++i) strings.push("element");
    ints.push(1);
    c.join();
}
