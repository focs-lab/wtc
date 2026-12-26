#include "namesake_held.h"

long second_file() {
    long v = 0;
    shared.q.try_pop(v);
    return v + shared.sum();
}
