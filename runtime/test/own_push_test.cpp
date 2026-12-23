// Elements whose copy pushes another to the queue they are being pushed to
// (own_push.hpp).
//
//   allowed   on the topologies that take a cell or a ticket before the
//             element is built (generic, mpsc, jiffy; bounded, scq and
//             mpsc_settled): every element arrives once, whole, the outer
//             pushes' and the inner ones' each in their order
//   others    what the check must not take for such a push, on the four
//             that forbid it: a copy that pushes to another queue of the
//             same kind, a push after one whose copy threw, and a push that
//             the move out of a pop makes on the thread that is both sides
//   spsc, spmc, spsc_settled, spmc_settled
//             such a push where it is forbidden: aborts with WTC_CHECK,
//             and is not run without it
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>

#include "../../shim/bounded.hpp"
#include "../../shim/queue.hpp"
#include "lemma_util.hpp"

namespace {
using wtc::topology;

struct elem;
std::function<void(const elem&)> g_inner;  // the push an element's code makes

struct elem {
  int v = -1;
  bool on_copy = false, on_take = false, throws = false;
  std::string text;  // so that an element built over another leaks

  elem() = default;
  explicit elem(int value) : v(value), text(40, 'x') {}
  elem(const elem& o) : v(o.v), on_take(o.on_take), text(o.text) {
    if (o.throws) throw std::runtime_error("copy");
    if (o.on_copy) g_inner(elem(o.v + 1000));
  }
  elem(elem&& o) noexcept : v(o.v), on_copy(o.on_copy), on_take(o.on_take), text(std::move(o.text)) {}
  elem& operator=(elem&& o) noexcept {
    v = o.v;
    text = std::move(o.text);
    if (o.on_take) g_inner(elem(o.v + 1000));
    return *this;
  }
};

elem pushing(int v) {
  elem e(v);
  e.on_copy = true;
  return e;
}

template <class T>
void put(wtc::queue<T>& q, const T& e) {
  q.push(e);
}
template <class T>
void put(wtc::bounded<T>& q, const T& e) {
  EXPECT(q.try_push(e));
}

// Pops 0 to n-1 and 1000 to 1000+n-1, each run in its order.
template <class Q>
void drain(Q& q, int n, const char* what) {
  int next[2] = {0, 0};
  elem e;
  while (next[0] + next[1] < 2 * n && q.try_pop(e)) {
    const int run = e.v >= 1000;
    EXPECT(e.v == run * 1000 + next[run] && e.text == std::string(40, 'x'));
    ++next[run];
  }
  EXPECT(!q.try_pop(e));
  if (next[0] != n || next[1] != n) {
    std::fprintf(stderr, "%s: %d and %d of %d arrived\n", what, next[0], next[1], n);
    EXPECT(false);
  }
}

template <class Q>
void nested(Q& q, int n, const char* what) {
  g_inner = [&](const elem& e) { put(q, e); };
  for (int i = 0; i < n; ++i) {
    const elem e = pushing(i);
    // The copy into e above is elided; this one pushes.
    put(q, e);
  }
  drain(q, n, what);
}

void allowed() {
  for (topology t : {topology::generic, topology::mpsc, topology::jiffy}) {
    wtc::queue<elem> q(t);
    nested(q, 300, "queue");
  }
  for (topology t : {topology::generic, topology::spsc, topology::mpsc, topology::spmc, topology::scq,
                     topology::mpsc_settled}) {
    wtc::bounded<elem> q(t, 64, false, wtc::wait_policy::spin);
    nested(q, 30, "bounded");
  }
}

template <class Q>
void others_on(Q& q, Q& second) {
  elem e;
  // Its copy pushes to another queue.
  g_inner = [&](const elem& x) { put(second, x); };
  put(q, pushing(1));
  EXPECT(q.try_pop(e) && e.v == 1);
  EXPECT(second.try_pop(e) && e.v == 1001);
  // The move out of a pop pushes to the queue popped from.
  g_inner = [&](const elem& x) { put(q, x); };
  elem taken(3);
  taken.on_take = true;
  put(q, taken);
  EXPECT(q.try_pop(e) && e.v == 3);
  EXPECT(q.try_pop(e) && e.v == 1003);
  EXPECT(!q.try_pop(e));
}

void others() {
  for (topology t : {topology::spsc, topology::spmc}) {
    wtc::queue<elem> q(t), second(t);
    others_on(q, second);
    // A copy that throws leaves the queue ready for the next push. (The
    // bounded ring's pushes are noexcept.)
    elem bad(4), e;
    bad.throws = true;
    bool threw = false;
    try {
      q.push(bad);
    } catch (const std::runtime_error&) {
      threw = true;
    }
    EXPECT(threw);
    q.push(elem(5));
    EXPECT(q.try_pop(e) && e.v == 5);
  }
  for (topology t : {topology::spsc_settled, topology::spmc_settled}) {
    wtc::bounded<elem> q(t, 8, false, wtc::wait_policy::spin), second(t, 8, false, wtc::wait_policy::spin);
    others_on(q, second);
  }
}

[[maybe_unused]] void forbidden(const std::string& tag) {
  if (tag == "spsc" || tag == "spmc") {
    wtc::queue<elem> q(tag == "spsc" ? topology::spsc : topology::spmc);
    nested(q, 1, tag.c_str());
  } else {
    wtc::bounded<elem> q(tag == "spsc_settled" ? topology::spsc_settled : topology::spmc_settled, 8, false,
                         wtc::wait_policy::spin);
    nested(q, 1, tag.c_str());
  }
}
}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "allowed";
  if (mode == "allowed") allowed();
  else if (mode == "others") others();
#ifdef WTC_CHECK
  else if (mode == "spsc" || mode == "spmc" || mode == "spsc_settled" || mode == "spmc_settled") forbidden(mode);
#endif
  else {
    std::fprintf(stderr, "own_push_test: unknown mode %s\n", mode.c_str());
    return 2;
  }
  if (lemma::failures.load()) {
    std::fprintf(stderr, "own_push_test %s: %d failure(s)\n", mode.c_str(), lemma::failures.load());
    return 1;
  }
  std::printf("own_push_test %s: ok\n", mode.c_str());
  return 0;
}
