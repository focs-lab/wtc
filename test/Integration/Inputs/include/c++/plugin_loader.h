// What a library that loads plugins declares, as GModule, libltdl, Qt and
// POCO do. The directory's name makes it a header of the system's to the
// compiler (systemCode, LibraryModels.h), as one under /usr/include is.
#pragma once

extern "C" {
void *loader_symbol(const char *file, const char *name);
int loader_symbol_to(const char *file, const char *name, void **out);
void loader_fill(const char *file, void *table, int n);
void loader_run(const char *file, const char *name, void *data);
}

struct loader_object {
    virtual ~loader_object();
    virtual void *metacast(const char *interface);
};
loader_object *loader_instance(const char *file);
template <class T> T loader_cast(loader_object *o) { return static_cast<T>(o ? o->metacast("plugin") : nullptr); }

template <class Base> class class_loader {
    const char *file;

public:
    explicit class_loader(const char *f) : file(f) {}
    Base *create(const char *name) { return reinterpret_cast<Base *(*)()>(loader_symbol(file, name))(); }
};
