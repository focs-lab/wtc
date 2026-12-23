#pragma once

#include "queue.hpp"

#include <thread>

// Both start a thread that pushes 100000 elements to the queue; defined in
// escape_in_library_template_other.cpp.
struct client {
    std::thread pusher;
    explicit client(wtc::queue<int> *q);
};
std::thread *push_elsewhere(wtc::queue<int> *q);
