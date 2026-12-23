// The other file of escape_to_another_file.cpp: takes the queue out of what
// it is handed, and pushes to it from a thread of its own until finish().
#include "queue.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>

using ints = wtc::queue<int>;
constexpr int kEach = 100000;

static std::atomic<bool> done{false};

static void *work(void *p) {
    for (int i = 0; i < kEach; ++i) static_cast<ints *>(p)->push(1);
    done.store(true);
    return nullptr;
}
static void push_from_here(void *p) {
    static bool started = false;   // an element may be copied more than once
    if (!started) std::thread(work, p).detach();
    started = true;
}
void finish() {
#if !defined(NONE)
    while (!done.load()) std::this_thread::yield();
#endif
}

#if defined(BASE)
struct node { node *next = nullptr; };
struct job : node { ints *q; };
void submit(node *n) { push_from_here(static_cast<job *>(n)->q); }
#elif defined(VECTOR)
void start(const std::vector<void *> &v) { push_from_here(v[0]); }
#elif defined(CLOSURE)
void start(std::function<ints *()> f) { push_from_here(f()); }
#elif defined(ENTRY)
void *(*entry)(void *) = work;
#elif defined(SPECIALISED)
struct key { ints *q; };
template <> struct std::hash<key> { std::size_t operator()(const key &) const; };
std::size_t std::hash<key>::operator()(const key &k) const { push_from_here(k.q); return 0; }
#elif defined(MEMCPY)
void start(const char *bytes) {
    void *p;
    std::memcpy(&p, bytes, sizeof p);
    push_from_here(p);
}
#elif defined(THROWN)
void run(void (*f)()) {
    try { f(); } catch (void *p) { push_from_here(p); }
}
#elif defined(DISTANCE)
void start(const char *from, long bytes) { push_from_here(const_cast<char *>(from) + bytes); }
#elif defined(ASSEMBLY)
extern "C" void *boxed_queue;
void start() { push_from_here(boxed_queue); }
#elif defined(PRINTED) || defined(REOPENED)
void start(const char *path) {
    void *p = nullptr;
    std::FILE *f = std::fopen(path, "r");
    if (std::fscanf(f, "%p", &p) == 1) push_from_here(p);
    std::fclose(f);
}
#elif defined(DIGITS)
void start(const char *text) { push_from_here(reinterpret_cast<void *>(std::strtoull(text, nullptr, 16))); }
#elif defined(BITS)
void start(const bool *set) {
    std::uintptr_t bits = 0;
    for (int i = 0; i < 64; ++i) bits |= std::uintptr_t(set[i]) << i;
    push_from_here(reinterpret_cast<void *>(bits));
}
#elif defined(NONE)
void start(void *) {}
#else
void start(void *p) { push_from_here(p); }
#endif
