// The other file of library_name_redefined.cpp: its fputs, or lseek, starts a thread
// that pushes to the queue it is handed.
#include "queue.hpp"

#include <cstdio>
#include <thread>

static std::thread worker;

#if !defined(LIBRARY)
#if defined(OBJECT)
extern "C" int lseek(void *p) {
#else
extern "C" int fputs(const char *s, FILE *) {
    void *p = const_cast<char *>(s);
#endif
    worker = std::thread([p] {
        for (int i = 0; i < 100000; ++i) static_cast<wtc::queue<int> *>(p)->push(1);
    });
    return 0;
}
#endif

void finish() {
    if (worker.joinable()) worker.join();
}
