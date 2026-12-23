#include "shared_inline_function.h"

#include <thread>

static wtc::queue<int> many;  // two producers: general-purpose

void theirs(int out[3]) {
    auto fill = [] { for (int i = 0; i < 20000; ++i) send(many, 1); };
    std::thread a(fill), b(fill);
    a.join();
    b.join();
    out[0] = drain(many);
    wtc::queue<int> q;
    for (int i = 0; i < 5; ++i) send_mixed(q, i);
    out[1] = drain_into(q);
    app x;
    x.q.push(1);
    out[2] = drain(x.q);
}
