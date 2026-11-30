#pragma once
#include "other_unit.h"
template <unsigned N> struct L;
// An explicit specialisation is an ordinary class: its key function, run,
// is defined in the other file, so the test only declares its vtable.
template <> struct L<1u> {
    int tag;
    L() : tag(1) {}
    virtual void run(void *q);
};
