// The other file of escape_points_to_virtual.cpp: Sink's vtable, with its
// key function.
#include "other_unit.h"
#include <cstddef>
struct Sink {
    virtual std::size_t take(void *h);
};
std::size_t Sink::take(void *h) { return static_cast<LQ<int> *>(h)->pending(); }
