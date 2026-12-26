// A type of the name the other file has one of (namesake_moved.cpp).
#include "queue.hpp"

namespace {
struct job { long v; };
wtc::queue<job> q;
}

long first_file() {
    q.push(job{1});
    job j{};
    q.try_pop(j);
    return j.v;
}
