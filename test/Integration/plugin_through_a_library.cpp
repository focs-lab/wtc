// A plugin, loaded by a library the program is linked with, pushes to the
// queue it is handed while the program does. The library stands for any
// in the system's directories: it holds no code of the program's, and the
// program names no dlopen, so that the program was taken for whole and
// its queue made the ring for one producer, which aborts under WTC_CHECK
// at the second. The shapes in which a plugin's functions reach the
// program have no end: a symbol cast to a function (SYMBOL); a function
// written through a void ** (OUT); a function copied from a symbol by
// memcpy (COPIED); one through an integer (NUMBER); an object a function
// makes and hands out as void * (FACTORY); a table of functions the
// plugin has (TABLE); the program's own table, filled symbol by symbol
// (OWN_TABLE); the same through a moving pointer (OWN_SLOTS); the same by
// memcpy at an offset (OWN_OFFSETS); an object the library's header casts
// (METACAST); one dynamic_cast finds (DYNAMIC); one a template of the
// header makes (LOADER); a table the library fills (FILLED); the queue
// handed on by the library (HANDED). So any library but those of C, C++
// and the compiler may load what is not seen. A configuration file and
// CCC_OVERRIDE_OPTIONS can name one out of the driver's sight (CONFIG).
// Linked with the usual ones alone (ALONE), the program is whole.
//
// REQUIRES: system-linux, x86_64-cir
//
// DEFINE: %{shared} = %clangxx -std=c++17 -I%shim -DWTC_CHECK -O1 -shared -fPIC
// RUN: rm -rf %t.lib && mkdir -p %t.lib
// RUN: %{shared} %S/Inputs/plugin_loader.cpp -o %t.lib/libwtcloader.so -ldl
// RUN: %{shared} %S/Inputs/plugin.cpp -o %t.plugin.so -L%t.lib -lwtcloader -Wl,-rpath,%t.lib
//
// DEFINE: %{cc} = env WTC_CC_TEST_SYSDIR=%t.lib %wtc_cc -DWTC_CHECK -O1 -I%S/Inputs -lwtcloader
// RUN: %{cc} -DSYMBOL %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DOUT %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DCOPIED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DNUMBER %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DFACTORY %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DTABLE %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DOWN_TABLE %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DOWN_SLOTS %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DOWN_OFFSETS %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DMETACAST %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DDYNAMIC %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DLOADER %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DFILLED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: %{cc} -DHANDED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe %t.plugin.so
// RUN: echo "-L%t.lib -lwtcloader -Wl,-rpath,%t.lib" > %t.cfg
// RUN: %wtc_cc -DWTC_CHECK -O1 -I%S/Inputs -DSYMBOL --config=%t.cfg %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=CONFIG
// RUN: %t.exe %t.plugin.so
// RUN: env CCC_OVERRIDE_OPTIONS="# +-L%t.lib +-lwtcloader +-Wl,-rpath,%t.lib" %wtc_cc -DWTC_CHECK -O1 -I%S/Inputs -DSYMBOL %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=CONFIG
// RUN: %t.exe %t.plugin.so
// RUN: %wtc_cc -DWTC_CHECK -O1 -I%S/Inputs -DALONE -lm -ldl -lrt -latomic -lpthread %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=ALONE
// RUN: %t.exe
//
// CHECK: it matters because a library it is linked with may load code (wtcloader)
// CHECK-NOT: rewritten to
// CONFIG: remark: wtc: a queue escapes
// CONFIG-NOT: rewritten to
// ALONE: rewritten to spsc

#include "include/c++/plugin_loader.h"
#include "plugin.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

static ints q;

int main(int, char **argv) {
    const char *file = argv[1];
#if defined(SYMBOL)
    auto start = reinterpret_cast<void (*)(ints *)>(loader_symbol(file, "plugin_start"));
    auto stop = reinterpret_cast<void (*)()>(loader_symbol(file, "plugin_stop"));
    start(&q);
#elif defined(OUT)
    void (*start)(ints *);
    void (*stop)();
    loader_symbol_to(file, "plugin_start", reinterpret_cast<void **>(&start));
    loader_symbol_to(file, "plugin_stop", reinterpret_cast<void **>(&stop));
    start(&q);
#elif defined(COPIED)
    void *from[] = {loader_symbol(file, "plugin_start"), loader_symbol(file, "plugin_stop")};
    void (*start)(ints *);
    void (*stop)();
    std::memcpy(&start, &from[0], sizeof start);
    std::memcpy(&stop, &from[1], sizeof stop);
    start(&q);
#elif defined(NUMBER)
    const auto number = reinterpret_cast<std::uintptr_t>(loader_symbol(file, "plugin_start"));
    auto start = reinterpret_cast<void (*)(ints *)>(number);
    auto stop = reinterpret_cast<void (*)()>(loader_symbol(file, "plugin_stop"));
    start(&q);
#elif defined(FACTORY)
    auto make = reinterpret_cast<void *(*)()>(loader_symbol(file, "plugin_create_void"));
    auto *p = static_cast<plugin *>(make());
    p->start(&q);
#elif defined(TABLE)
    auto *t = static_cast<const plugin_table *>(loader_symbol(file, "plugin_functions"));
    t->start(&q);
#elif defined(OWN_TABLE)
    static plugin_table t;
    static const char *const names[] = {"plugin_start", "plugin_stop"};
    for (int i = 0; i < 2; ++i) reinterpret_cast<void **>(&t)[i] = loader_symbol(file, names[i]);
    t.start(&q);
#elif defined(OWN_SLOTS)
    static plugin_table t;
    auto **slot = static_cast<void **>(static_cast<void *>(&t));
    for (const char *name : {"plugin_start", "plugin_stop"}) *slot++ = loader_symbol(file, name);
    t.start(&q);
#elif defined(OWN_OFFSETS)
    static plugin_table t;
    static const struct { const char *name; std::size_t at; } wanted[] = {
        {"plugin_start", offsetof(plugin_table, start)}, {"plugin_stop", offsetof(plugin_table, stop)}};
    for (auto &w : wanted) {
        void *f = loader_symbol(file, w.name);
        std::memcpy(reinterpret_cast<char *>(&t) + w.at, &f, sizeof f);
    }
    t.start(&q);
#elif defined(METACAST)
    auto *p = loader_cast<plugin *>(loader_instance(file));
    p->start(&q);
#elif defined(DYNAMIC)
    auto *p = dynamic_cast<plugin *>(loader_instance(file));
    p->start(&q);
#elif defined(LOADER)
    class_loader<plugin> l(file);
    plugin *p = l.create("plugin_create");
    p->start(&q);
#elif defined(FILLED)
    static plugin_table t;
    loader_fill(file, &t, 2);
    t.start(&q);
#elif defined(HANDED)
    loader_run(file, "plugin_start", &q);
#else
    (void)file;
#endif
    for (int i = 0; i < kEach; ++i) q.push(1);
#if defined(SYMBOL)
    stop();
#elif defined(OUT)
    stop();
#elif defined(COPIED)
    stop();
#elif defined(NUMBER)
    stop();
#elif defined(FACTORY)
    p->stop();
#elif defined(TABLE)
    t->stop();
#elif defined(OWN_TABLE)
    t.stop();
#elif defined(OWN_SLOTS)
    t.stop();
#elif defined(OWN_OFFSETS)
    t.stop();
#elif defined(METACAST)
    p->stop();
#elif defined(DYNAMIC)
    p->stop();
#elif defined(LOADER)
    p->stop();
#elif defined(FILLED)
    t.stop();
#elif defined(HANDED)
    loader_run(file, "plugin_stop_with", nullptr);
#endif
    int n = 0;
    while (q.try_pop()) ++n;
#if defined(ALONE)
    return n != kEach;
#else
    return n != 2 * kEach;
#endif
}
