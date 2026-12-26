// The other file of queue_destroyed_while_read.cpp: a thread of its own ends
// the program once the element is popped.
#include <atomic>
#include <cstdlib>
#include <thread>

extern std::atomic<bool> popped;
static struct watchdog {
    watchdog() {
        new std::thread([] {
            while (!popped) std::this_thread::yield();
            std::exit(0);
        });
    }
} of_popped;
