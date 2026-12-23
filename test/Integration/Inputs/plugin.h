// What the program and its plugin share.
#pragma once
#include "queue.hpp"

constexpr int kEach = 20000;
using ints = wtc::queue<int>;
struct plugin {
    virtual ~plugin() = default;
    virtual void start(ints *q) = 0;
    virtual void stop() = 0;
};
struct plugin_table {
    void (*start)(ints *);
    void (*stop)();
};
