// What both files of constructor_shared_with_another_file.cpp build their
// queues with: each emits these inline functions, and the linker keeps one
// copy.
#include "queue.hpp"

constexpr int kEach = 100000;

#if defined(FACTORY)
inline wtc::queue<int> *make() { return new wtc::queue<int>; }
#elif defined(TEMPLATE)
template <class T> T *build() { return new T; }
inline wtc::queue<int> *make() { return build<wtc::queue<int>>(); }
#elif defined(FILLED) || defined(COUNTED)
#include "thread.hpp"

#include <vector>

inline long count(wtc::queue<int> &q) {
    long sum = 0;
    int v;
    while (q.try_pop(v)) sum += v;
    return sum;
}
#if defined(FILLED)
inline long run(void (*fill)(void *)) {
    wtc::queue<int> q;
    auto t = wtc::spawn(fill, &q);
    t.join();
    return count(q);
}
#else
inline long run(int threads, void (*fill)(void *)) {
    wtc::queue<int> q;
    std::vector<std::thread> ts;
    for (int i = 0; i < threads; i++) ts.push_back(wtc::spawn(fill, &q));
    for (auto &t : ts) t.join();
    return count(q);
}
#endif
#else
struct app {
    wtc::queue<int> q;
#if defined(OUTLINE)
    app();
#else
    app() {}
#endif
};
static app own;   // each file's
#define make() (&own.q)
#endif

int other_file_sum();
