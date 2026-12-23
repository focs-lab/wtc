#include "queue.hpp"

#include <atomic>
#include <cstdio>
#include <thread>

#ifdef PUBLISHED
extern std::atomic<void *> published;
extern "C" void start();
static void *handle() { start(); return published.load(); }
#else
extern "C" void *start();
static void *handle() { return start(); }
#endif

int main() {
    auto *q = static_cast<wtc::queue<int> *>(handle());
    std::atomic<int> got{0};
    auto consume = [&] { while (got.load() < 200000) if (q->try_pop()) ++got; };
    std::thread a(consume), b(consume);
    a.join();
    b.join();
    std::printf("got %d\n", got.load());
}
