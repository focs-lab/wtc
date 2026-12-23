// The hazard-pointer domain across shared objects (hazard.hpp): the
// program builds a queue and a shared object pops from it, its pop held
// inside its taker while the program pushes and pops through fifty
// segments. The segment under the held pop must not be freed: the program's
// scans, one at every retire, must see the slot of a thread that took its
// record in the other module. Freed memory is overwritten.
//
//   hazard_dso_test           the object linked with the program
//   hazard_dso_dlopen_test F  the object F loaded with dlopen (built with
//                             WTC_TEST_DLOPEN), not RTLD_GLOBAL
//   hazard_dso_alone_test F   the same, from a program that exports nothing
#include <malloc.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>

#include "hazard_dso.hpp"

#ifdef WTC_TEST_DLOPEN
#include <dlfcn.h>
#endif

#ifdef WTC_TEST_POISON_FREED
// As in hazard_test.cpp; the shared object's frees come here too.
void operator delete(void* p) noexcept {
    if (p) {
        std::memset(p, 0xdb, malloc_usable_size(p));
        __asm__ __volatile__("" : : "r"(p) : "memory");
    }
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }
void operator delete(void* p, std::align_val_t) noexcept { operator delete(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { operator delete(p); }
#endif

namespace {
int failures = 0;

#define EXPECT(c)                                                                \
    do {                                                                         \
        if (!(c)) {                                                              \
            std::fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #c); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

template <class Q>
void held(const char* name, bool (*take)(Q*, dso::gate*, dso::item*)) {
    Q q;
    // The held pop takes the first segment's last element, so that the
    // next pop here moves the head past that segment and retires it.
    for (long i = 0; i < 8; ++i) q.push(dso::item(i));
    dso::item out;
    for (long i = 0; i < 7; ++i) EXPECT(q.try_pop(out) && out.is(i));
    dso::gate g;
    dso::item held;
    bool got = false;
    std::thread reader([&] { got = take(&q, &g, &held); });
    while (!g.at.load()) std::this_thread::yield();
    for (long i = 8; i < 400; ++i) {
        q.push(dso::item(i));
        EXPECT(q.try_pop(out) && out.is(i));
    }
    g.go.store(true);
    reader.join();
    std::printf("%s: the held pop %s element %ld\n", name, got ? "took" : "missed", held.word[0]);
    EXPECT(got && held.is(7));
}
}  // namespace

int main(int argc, char** argv) {
#ifdef WTC_TEST_DLOPEN
    void* lib = argc > 1 ? dlopen(argv[1], RTLD_NOW | RTLD_LOCAL) : nullptr;
    if (!lib) {
        std::fprintf(stderr, "hazard_dso_test: dlopen: %s\n", argc > 1 ? dlerror() : "no file given");
        return 2;
    }
    const auto take_general = reinterpret_cast<decltype(&dso_take_general)>(dlsym(lib, "dso_take_general"));
    const auto take_spmc = reinterpret_cast<decltype(&dso_take_spmc)>(dlsym(lib, "dso_take_spmc"));
    const auto domain = reinterpret_cast<decltype(&dso_domain)>(dlsym(lib, "dso_domain"));
#else
    (void)argc, (void)argv;
    const auto take_general = &dso_take_general;
    const auto take_spmc = &dso_take_spmc;
    const auto domain = &dso_domain;
#endif
    std::printf("the shared object %s the program's domain\n",
                domain() == &wtc::rt::hazard::g_chunks ? "uses" : "does not use");
    held<dso::general>("general", take_general);
    held<dso::spmc>("spmc", take_spmc);
    EXPECT(domain() == &wtc::rt::hazard::g_chunks);
    if (failures) {
        std::fprintf(stderr, "hazard_dso_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("hazard_dso_test: ok\n");
    return 0;
}
