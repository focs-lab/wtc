// Refused: a virtual call no function here fits, on an object of the
// program's own class, that returns a std::string through memory. The slot of
// the string, the first argument, is not the object: this is no call of
// libstdc++'s.
//
// RUN: %wtc_cc --lift -O1 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: locked wait cv in Pool not lifted: (k) the section of mutex in Pool::finish calls through a pointer the pass cannot resolve, which may change what the predicate reads

#include "Inputs/pool.h"
#include <cstdlib>
#include <string>

std::atomic<long> count{0};
class Pool;
Pool *gpool;
struct Act { virtual std::string name() = 0; };

class Pool {
public:
    explicit Pool(int n) { start(n); }
    ~Pool() { for (auto &t : threads) t.join(); }
    void push(int v) {
        q.push(v);
        std::unique_lock<std::mutex> lock(mutex);
        cv.notify_one();
    }
    void finish(Act *a) {
        std::unique_lock<std::mutex> lock(mutex);
        a->name();
        cv.notify_all();
    }
    Queue<int> q;
    std::atomic<bool> done{false};
private:
    void start(int n) { for (int i = 0; i < n; ++i) worker(i); }
    void worker(int) {
        threads.emplace_back([this]() {
            int v;
            bool got = false;
            while (true) {
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    cv.wait(lock, [this, &v, &got]() { got = q.pop(v); return got || done; });
                }
                if (!got) return;
                ++count;
            }
        });
    }
    std::vector<std::thread> threads;
    std::mutex mutex;
    std::condition_variable cv;
};
int main(int argc, char **argv) {
    int rounds = argc > 2 ? std::atoi(argv[2]) : 200;
    Act *a = *reinterpret_cast<Act **>(std::getenv("PLUGIN"));
    for (int r = 0; r < rounds; ++r) {
        Pool pool(argc > 1 ? std::atoi(argv[1]) : 2);
        gpool = &pool;
        for (int k = 1; k <= 100; ++k) pool.push(k);
        pool.finish(a);
    }
    std::printf("tasks %ld expected %ld\n", count.load(), 101L * rounds);
}
