#pragma once
#include "other_unit.h"

// Its key function, run, is defined in the other file, so the test's file
// only declares its vtable.
struct L {
    int tag;
    L() : tag(1) {}
    virtual void run(void *q);
};
