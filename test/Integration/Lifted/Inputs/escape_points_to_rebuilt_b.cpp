// The other file of escape_points_to_rebuilt.cpp.
#include "other_unit.h"
#include <cstddef>
extern "C" std::size_t their_pending(void *q) { return static_cast<LQ<int> *>(q)->pending(); }
