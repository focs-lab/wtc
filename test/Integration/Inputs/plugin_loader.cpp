// The library of plugin_loader.h.
#include "include/c++/plugin_loader.h"
#include "queue.hpp"

#include <dlfcn.h>

void *loader_symbol(const char *file, const char *name) {
    void *h = dlopen(file, RTLD_NOW);
    return h ? dlsym(h, name) : nullptr;
}
int loader_symbol_to(const char *file, const char *name, void **out) {
    return (*out = loader_symbol(file, name)) != nullptr;
}
void loader_fill(const char *file, void *table, int n) {
    static const char *const names[] = {"plugin_start", "plugin_stop"};
    for (int i = 0; i < n; ++i) static_cast<void **>(table)[i] = loader_symbol(file, names[i]);
}
void loader_run(const char *file, const char *name, void *data) {
    reinterpret_cast<void (*)(void *)>(loader_symbol(file, name))(data);
}
loader_object::~loader_object() {}
void *loader_object::metacast(const char *) { return nullptr; }
loader_object *loader_instance(const char *file) {
    return reinterpret_cast<loader_object *(*)()>(loader_symbol(file, "plugin_instance"))();
}

// A queue may pass between modules only if they share the domain of hazard
// pointers (runtime/hazard.hpp). The library has a use of it, so that the
// linker exports the program's and the plugin binds to that one.
void loader_shares_the_domain(wtc::queue<int> *q) {
    int v;
    q->push(1);
    q->try_pop(v);
}
