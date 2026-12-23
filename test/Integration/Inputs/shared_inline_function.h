#include "queue.hpp"

// What two files of one program share: inline functions that push and pop,
// one small and one too big to inline, and a class with an inline
// constructor that builds a queue.
inline void send(wtc::queue<int>& q, int v) { q.push(v); }

inline int mix(int v) {
    unsigned h = static_cast<unsigned>(v);
    for (int i = 0; i < 40; ++i) h = h * 31 + (h >> 7) + static_cast<unsigned>(i);
    return static_cast<int>(h >> 1);
}
inline void send_mixed(wtc::queue<int>& q, int v) {
    for (int r = 0; r < 2; ++r) {
        const int k = mix(v + r);
        if (k == 12345) q.push(k + 1);
        else if (k % 7 == 3) q.push(k - 1);
        else if (k % 5 == 1) q.push(mix(k));
        else q.push(v);
    }
}
inline int drain(wtc::queue<int>& q) {
    int n = 0;
    while (q.try_pop()) ++n;
    return n;
}
inline int drain_into(wtc::queue<int>& q) {
    int n = 0, v = 0;
    while (q.try_pop(v)) ++n;
    return n;
}

struct app {
    wtc::queue<int> q;
    app() {}
};

void theirs(int out[3]);
