// The shared object of hazard_dso_test.cpp.
#include "hazard_dso.hpp"

#include <thread>

namespace {
template <class Q>
bool take(Q* q, dso::gate* g, dso::item* out) {
    return q->consume([&](dso::item&& e) noexcept {
        g->at.store(true);
        while (!g->go.load()) std::this_thread::yield();
        *out = e;
    });
}
}  // namespace

bool dso_take_general(dso::general* q, dso::gate* g, dso::item* out) { return take(q, g, out); }
bool dso_take_spmc(dso::spmc* q, dso::gate* g, dso::item* out) { return take(q, g, out); }
const void* dso_domain() { return &wtc::rt::hazard::g_chunks; }
