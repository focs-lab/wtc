// A whole program whose queue's address a library may hold: a logger that
// keeps it beside the std::ofstream it hands to libstdc++ (the default), a
// std::map keyed by it, printed to stderr (KEPT). A library has no
// operation on a queue, so nothing it holds adds a thread, and the queue is
// specialised. What does add one is seen: a function the library calls
// back, through the pointer it was given (CALLED) or because it takes the
// place of the library's own (REPLACED). Where other code may operate on the
// queue, a file loaded at run time (LOADED) or assembly that names what is
// here (NAMED), its address leaving is an escape again. With two queues of
// a type, an operation on a handle a library hands back may be on either
// (RETURNED).
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=SPECIALISED
// RUN: %t.exe %t.log
// RUN: %wtc_cc -O1 -DKEPT %s -o %t.kept.exe 2>&1 | FileCheck %s --check-prefix=SPECIALISED
// RUN: %t.kept.exe %t.log
// RUN: %wtc_cc -O1 -DCALLED %s -o %t.called.exe 2>&1 | FileCheck %s --check-prefix=REFUSED
// RUN: %t.called.exe %t.log
// RUN: %wtc_cc -O1 -DREPLACED %s -o %t.replaced.exe 2>&1 | FileCheck %s --check-prefix=COUNTED
// RUN: %t.replaced.exe %t.log
// RUN: %wtc_cc -O1 -DKEPT -DLOADED %s -o %t.loaded.exe 2>&1 | FileCheck %s --check-prefix=REFUSED
// RUN: %t.loaded.exe %t.log
// RUN: %wtc_cc -O1 -DKEPT -DNAMED %s -o %t.named.exe 2>&1 | FileCheck %s --check-prefix=REFUSED
// RUN: %t.named.exe %t.log
// RUN: %wtc_cc -O1 -DRETURNED %s -o %t.returned.exe 2>&1 | FileCheck %s --check-prefix=REFUSED
// RUN: %t.returned.exe %t.log
//
// SPECIALISED-NOT: escapes
// SPECIALISED: rewritten to spsc
// REFUSED: now unknown
// REFUSED-NOT: rewritten to
// COUNTED: (producers: many, consumers: 1)

#include "queue.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <fstream>
#include <map>
#include <pthread.h>
#include <string>
#include <thread>

constexpr int kEach = 20000;

#if defined(CALLED)
// The thread's exit hands the queue to a function that pushes to it.
static wtc::queue<int> q;
static void push_last(void *p) {
    for (int i = 0; i < kEach; ++i) static_cast<wtc::queue<int> *>(p)->push(1);
}
int main() {
    pthread_key_t key;
    pthread_key_create(&key, push_last);
    std::thread t([key] { pthread_setspecific(key, &q); });
    for (int i = 0; i < kEach; ++i) q.push(1);
    t.join();
    long sum = 0;
    int v;
    while (q.try_pop(v)) sum += v;
    return sum == 2L * kEach ? 0 : 1;
}
#elif defined(REPLACED)
// Called by the library, on any thread that allocates there.
static wtc::queue<int> q;
static std::atomic<bool> counting{false};
static thread_local bool inside;
void *operator new(std::size_t n) {
    if (counting && !inside) {
        inside = true;
        q.push(1);
        inside = false;
    }
    return std::malloc(n);
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
int main(int, char **argv) {
    { std::ofstream out(argv[1]); counting = true; out << 1; counting = false; }
    int v;
    while (q.try_pop(v)) {}
    return 0;
}
#elif defined(RETURNED)
// The library keeps both and hands back the second.
static wtc::queue<int> first, second;
struct pair { wtc::queue<int> *q; };
int main() {
    pthread_key_t key;
    pthread_key_create(&key, nullptr);
    pthread_setspecific(key, &second);
    std::thread t([] { for (int i = 0; i < kEach; ++i) second.push(1); });
    auto *back = static_cast<wtc::queue<int> *>(pthread_getspecific(key));
    for (int i = 0; i < kEach; ++i) back->push(1);
    first.push(1);
    t.join();
    long sum = 0;
    int v;
    while (second.try_pop(v)) sum += v;
    return sum == 2L * kEach && first.try_pop(v) ? 0 : 1;
}
#elif defined(KEPT)
static wtc::queue<int> q;
#if defined(NAMED)
__asm__(".globl also_q\n.set also_q, _ZL1q");
#endif
int main() {
    std::map<wtc::queue<int> *, std::string> names;
    names[&q] = "q";
    std::fprintf(stderr, "%s is %p\n", names[&q].c_str(), static_cast<void *>(&q));
#if defined(LOADED)
    if (void *f = dlsym(RTLD_DEFAULT, "a_plugin_takes_a_queue")) reinterpret_cast<void (*)(void *)>(f)(&q);
#endif
    std::thread t([] { for (int i = 0; i < kEach; ++i) q.push(1); });
    t.join();
    long sum = 0;
    int v;
    while (q.try_pop(v)) sum += v;
    return sum == kEach ? 0 : 1;
}
#else
class logger {
    wtc::queue<std::string> lines;
    std::ofstream out;
    std::atomic<bool> stop{false};
    std::thread writer;
    void run() {
        std::string line;
        for (;;) {
            const bool last = stop;
            if (lines.try_pop(line)) out << line << '\n';
            else if (last) return;
        }
    }

public:
    explicit logger(const char *path) : out(path), writer(&logger::run, this) {}
    ~logger() {
        stop = true;
        writer.join();
    }
    void log(int n) { lines.push("line " + std::to_string(n)); }
};
int main(int, char **argv) {
    {
        logger l(argv[1]);
        for (int i = 0; i < 1000; ++i) l.log(i);
    }
    std::ifstream in(argv[1]);
    std::string line;
    int n = 0;
    while (std::getline(in, line)) ++n;
    return n == 1000 ? 0 : 1;
}
#endif
