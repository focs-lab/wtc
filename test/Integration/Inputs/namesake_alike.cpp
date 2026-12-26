// Types of the names and the fields the other file's have, and other code
// (namesake_alike.cpp).
#include "queue.hpp"

namespace {
struct job {
    long v = 0;
    job() = default;
    job(long v) : v(v) {}
    job(job&& o) : v(o.v) {}
    job& operator=(job&&) = default;
};
wtc::queue<job> q;
}

static long local() {
    struct note {
        long v = 0;
        note() = default;
        note(long v) : v(v) {}
        note(const note& o) : v(o.v) {}
        note& operator=(const note&) = default;
    };
    static wtc::queue<note> n;
    const note one{1};
    n.push(one);
    note out;
    n.try_pop(out);
    return out.v;
}

long first_file() {
    q.push(job{1});
    auto e = q.try_pop();
    return e->v + local();
}
