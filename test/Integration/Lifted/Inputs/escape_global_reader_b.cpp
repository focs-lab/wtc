// The other file of escape_copy_out.cpp and escape_publish_cell.cpp: it
// reads the queue the global points to as written, std::queue<int>'s
// deque, finish.cur - start.cur, without naming LQ.
#include <cstdio>
extern void *g;
void their_read() {
    void **w = static_cast<void **>(g);
    std::printf("b sees %ld\n", (long)(static_cast<int *>(w[6]) - static_cast<int *>(w[2])));
}
