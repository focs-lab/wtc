// wtc::rt::own_push_check: with WTC_CHECK, catches an element whose copy
// or move pushes to the queue the element is being pushed to, where that
// queue has one producer that builds each element in its cell and only then
// moves on to the next (spsc_ring.hpp, spmc_queue.hpp, and bounded_ring.hpp
// with one producer, built settled). The producer's position still names
// the cell being filled then, so the inner push builds its element in the
// same cell, and one of the two is lost. The queues' contracts forbid it;
// the segmented queues, whose pushes take their cells first, allow it.
#pragma once

#include <cstdio>
#include <cstdlib>

namespace wtc::rt {

// For as long as a push builds its element: filling is the queue's, read
// and written by its one producer.
class own_push_check {
public:
    own_push_check(bool& filling, const void* queue, const char* what) : filling_(filling) {
        if (filling_) {
            std::fprintf(stderr,
                         "wtc: %s contract violated: the copy or move of an element being pushed to queue %p "
                         "pushed to the same queue\n",
                         what, queue);
            std::abort();
        }
        filling_ = true;
    }
    // Also when the element's constructor throws.
    ~own_push_check() { filling_ = false; }
    own_push_check(const own_push_check&) = delete;
    own_push_check& operator=(const own_push_check&) = delete;

private:
    bool& filling_;
};

}  // namespace wtc::rt
