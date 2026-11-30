// The other file of escape_points_to_declared.cpp.
#include "other_unit.h"
#include <cstddef>
std::size_t keep_pending(void *q) { return static_cast<LQ<int> *>(q)->pending(); }
