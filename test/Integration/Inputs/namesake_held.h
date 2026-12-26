// A class of the program's with a member of an unnamed namespace's class.
#include "queue.hpp"

namespace {
struct options { int x = 0; };
}
struct engine {
    options o;
    wtc::queue<long> q;
    int y = 5;
    long sum() { return y + o.x; }
};
extern engine shared;
