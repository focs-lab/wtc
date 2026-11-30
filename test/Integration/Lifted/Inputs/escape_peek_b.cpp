// The other file: it reads the queue as written, std::queue<int>'s deque,
// finish.cur - start.cur, without naming LQ.
#include <cstdio>
extern "C" void their_peek(void *q) {
    void **w = static_cast<void **>(q);
    std::printf("b sees %ld\n", (long)(static_cast<int *>(w[6]) - static_cast<int *>(w[2])));
}
