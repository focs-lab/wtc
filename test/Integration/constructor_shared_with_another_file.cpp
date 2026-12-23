// A queue built in an inline function another file of the program emits as
// well: a struct's constructor (the default), a function that returns a new
// queue (FACTORY), one that calls a template which does (TEMPLATE), one
// that owns the queue and is told what fills it (FILLED), and by how many
// threads (COUNTED), where the choice is made at run time; or in a
// constructor only this file defines, which the other calls by the name of
// its other variant, an alias (OUTLINE). This
// file's queue has one producer, and the constructor's call was rewritten to
// build a ring for one; the linker kept this copy, so the other file's
// queue, with two producers, was that ring too, and lost elements. The call
// is left as it is. With no other file (ALONE) it is rewritten.
//
// RUN: %clangxx -std=c++17 -I%shim -O0 -c %S/Inputs/constructor_shared_with_another_file.cpp -o %t.other.o
// RUN: %wtc_cc -I%S/Inputs %s %t.other.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=SHARED
// RUN: %t.exe
// RUN: %clangxx -std=c++17 -I%shim -O0 -DFACTORY -c %S/Inputs/constructor_shared_with_another_file.cpp -o %t.factory.o
// RUN: %wtc_cc -I%S/Inputs -DFACTORY %s %t.factory.o -o %t.factory.exe 2>&1 | FileCheck %s --check-prefix=SHARED
// RUN: %t.factory.exe
// RUN: %clangxx -std=c++17 -I%shim -O0 -DTEMPLATE -c %S/Inputs/constructor_shared_with_another_file.cpp -o %t.template.o
// RUN: %wtc_cc -I%S/Inputs -DTEMPLATE %s %t.template.o -o %t.template.exe 2>&1 | FileCheck %s --check-prefix=SHARED
// RUN: %t.template.exe
// RUN: %clangxx -std=c++17 -I%shim -O0 -DFILLED -c %S/Inputs/constructor_shared_with_another_file.cpp -o %t.filled.o
// RUN: %wtc_cc -I%S/Inputs -DFILLED %s %t.filled.o -o %t.filled.exe 2>&1 | FileCheck %s --check-prefix=SHARED
// RUN: %t.filled.exe
// RUN: %clangxx -std=c++17 -I%shim -O0 -DCOUNTED -c %S/Inputs/constructor_shared_with_another_file.cpp -o %t.counted.o
// RUN: %wtc_cc -I%S/Inputs -DCOUNTED %s %t.counted.o -o %t.counted.exe 2>&1 | FileCheck %s --check-prefix=SHARED
// RUN: %t.counted.exe
// RUN: %clangxx -std=c++17 -I%shim -O0 -DOUTLINE -c %S/Inputs/constructor_shared_with_another_file.cpp -o %t.outline.o
// RUN: %wtc_cc -I%S/Inputs -DOUTLINE %s %t.outline.o -o %t.outline.exe 2>&1 | FileCheck %s --check-prefix=OUTLINE
// RUN: %t.outline.exe
// RUN: %wtc_cc -I%S/Inputs -DALONE %s -o %t.alone.exe 2>&1 | FileCheck %s --check-prefix=ALONE
// RUN: %t.alone.exe
//
// SHARED-NOT: rewritten to
// SHARED-NOT: specialised at run time: {{spsc|mpsc}}
// SHARED: not specialised{{.*}}: the queue is built in a function another file of the program may run for a queue of its own
// SHARED-NOT: rewritten to
// SHARED-NOT: specialised at run time: {{spsc|mpsc}}
// OUTLINE: queue @_ZL3own.q:
// OUTLINE-NOT: rewritten to
// ALONE: rewritten to spsc

#include "constructor_shared_with_another_file.h"
#include "thread.hpp"

#if defined(OUTLINE)
app::app() {}
#endif

static void produce(void *q) {
    for (int i = 0; i < kEach; ++i) static_cast<wtc::queue<int> *>(q)->push(1);
}

#if defined(FILLED) || defined(COUNTED)
int main() {
#if defined(FILLED)
    const long ours = run(produce);
#else
    const long ours = run(1, produce);
#endif
    return ours == kEach && other_file_sum() == 2 * kEach ? 0 : 1;
}
#else
int main() {
    wtc::queue<int> *q = make();
    auto t = wtc::spawn(produce, q);
    t.join();
    int sum = 0, v;
    while (q->try_pop(v)) sum += v;
#if defined(ALONE)
    return sum == kEach ? 0 : 1;
#else
    return sum == kEach && other_file_sum() == 2 * kEach ? 0 : 1;
#endif
}
#endif
