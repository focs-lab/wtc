// What hazard_dso_test.cpp and the shared object it uses share.
#pragma once

#include <atomic>
#include <cstddef>

#include "hazard.hpp"
#include "segment_queue.hpp"
#include "spmc_queue.hpp"

namespace dso {
// Holds its value in every word, so that a freed one does not look whole.
struct item {
    long word[4];
    explicit item(long v = -1) {
        for (long& w : word) w = v;
    }
    bool is(long v) const {
        for (long w : word)
            if (w != v) return false;
        return true;
    }
};
using general = wtc::rt::segment_queue<item, true, 8>;
using spmc = wtc::rt::spmc_queue<item, 8>;

struct gate {
    std::atomic<bool> at{false}, go{false};
};
}  // namespace dso

#define DSO_API extern "C" __attribute__((visibility("default")))

// Each pops one element, waits at g inside the taker, then reads it.
DSO_API bool dso_take_general(dso::general* q, dso::gate* g, dso::item* out);
DSO_API bool dso_take_spmc(dso::spmc* q, dso::gate* g, dso::item* out);
// The hazard domain this module uses.
DSO_API const void* dso_domain();
