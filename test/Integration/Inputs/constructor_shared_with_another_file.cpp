// The other file: two threads push to the queue it builds.
#include "constructor_shared_with_another_file.h"

#include <thread>

#if defined(FILLED) || defined(COUNTED)
static void push_all(void *q) {
    for (int i = 0; i < kEach; ++i) static_cast<wtc::queue<int> *>(q)->push(1);
}
static void push_from_two(void *q) {
    std::thread a(push_all, q), b(push_all, q);
    a.join();
    b.join();
}
int other_file_sum() {
#if defined(FILLED)
    return static_cast<int>(run(push_from_two));
#else
    return static_cast<int>(run(1, push_from_two));
#endif
}
#else
int other_file_sum() {
    wtc::queue<int> *q = make();
    auto produce = [q] { for (int i = 0; i < kEach; ++i) q->push(1); };
    std::thread a(produce), b(produce);
    a.join();
    b.join();
    int sum = 0, v;
    while (q->try_pop(v)) sum += v;
    return sum;
}
#endif
