#include "queue.hpp"

extern wtc::queue<long> there;
wtc::queue<long> back;

void echo() {
    for (int got = 0; got < 100000;)
        if (auto p = there.try_pop()) { back.push(*p); ++got; }
}
