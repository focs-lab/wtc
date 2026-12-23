// The analysis takes the shim's word that none of its functions hands out
// the queue it is called on (docs/audit.md): inside them the queue's address
// is replaced by a stand-in, so one that returned it, or gave it to a
// callback, would be an escape nobody sees. No function of the shim or the
// runtime returns its own object.
//
// RUN: not grep -nE "return +(\*|&\*|std::addressof\(\*)?this" %shim/queue.hpp %shim/bounded.hpp %shim/lifted.hpp %shim/c_queue.h %shim/../runtime/segment_queue.hpp %shim/../runtime/spmc_queue.hpp %shim/../runtime/spsc_ring.hpp %shim/../runtime/bounded_ring.hpp %shim/../runtime/index_ring.hpp
