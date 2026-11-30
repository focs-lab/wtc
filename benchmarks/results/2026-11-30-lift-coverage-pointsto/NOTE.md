# Which real programs' queues lift with the points-to closed world, 30 November 2026

**UNTIMED; verdicts only.** The verdicts are the point. The compile
times and peak memory below are single runs on a shared host, not
benchmark legs.

On 30 Nov 2026 the closed world of lifting (conditions (f) and (a),
`docs/lifting.md`) moved from a unification-based escape analysis to the
inclusion-based, field-sensitive points-to sets of
`mlir/include/WTC/Transforms/PointsTo.h`. This note reruns the
applications of `../2026-11-28-lift-coverage/` on the two builds:

- "main" is 0e47ee7;
- "points-to" is the branch `escape-switch`, the closed world on the new
  analysis.

Each build is the lifted build of one application as
`../2026-11-28-lift-coverage/NOTE.md` describes it: bench.cpp for spdlog
and CTPL, the SIGTERM driver, g3log's eight files and its performance
test, ferret's and dedup's files that hold the queues, the threads and
main. "CTPL model" is `test/Integration/Lifted/ctpl.cpp`.

Everything ran on a-p13 in the evaluation's container (Ubuntu 24.04),
given processors 20-39 and 60-79, with a 16 GB memory cap and one build at
a time. The applications are at the pins of 28 Nov 2026. The verdicts are
`verdicts-main.txt` and `verdicts-pointsto.txt`; each carries the `TIME`
line (`/usr/bin/time`: wall seconds, peak resident memory) of its build.

## Verdicts

| program | main | points-to |
|---|---|---|
| spdlog, bench.cpp | refused: "the global `_ZSt15__once_callable`, which is only declared here, may hold it" | refused: "the sets the analysis keeps grew past their bound, so code the pass does not see may name anything" |
| spdlog, SIGTERM driver | refused: "the global `stdout`, which is only declared here, may hold it" | refused: the same bound |
| CTPL, bench.cpp | refused: "the global `_ZSt15__once_callable` ..." | **lifted** |
| CTPL model | refused: "main prints a value that may point to it with printf" | **lifted** |
| g3log | refused: "the global `_ZSt4cerr`, which is only declared here, may hold it" | refused: "`kjellkod::Active::run`, whose address may reach code the pass does not see (`std::operator<<` writes a value that may point to it with `std::__ostream_insert` ...), may be handed it or hand it back"; also (a), a cast in `g3::LogWorkerImpl::bgSave` |
| ferret | lifted | lifted |
| dedup | refused: (a) "the global `conf`, which a file linked with this one names, may hold it"; (d) `queue_terminate` | refused: (d) `queue_terminate` only |

**What changed:**

- **CTPL's `bench.cpp` lifts again**, as it did before 23 Nov 2026.
- **The CTPL model lifts.** Its test records that it was a false refusal of the unification analysis. The test runs the lifted program with WTC_CHECK and under ThreadSanitizer, and every task runs once.
- **dedup** loses its (a) refusal: no path the sets follow leads from `conf` to a queue. It stays refused for (d).
- **spdlog's two programs** are refused because a set grew past the solver's bound (4,096 locations), so the outside may name anything. That is a refusal of precision, not a found escape.
- **g3log** is refused for a stream insertion that may write the address of the worker's `run`. That address reaches the outside through `std::function`'s storage: a union, one location.

## Compile cost of `wtc-cc --lift`

| program | main: s, peak MB | points-to: s, peak MB |
|---|---|---|
| spdlog, bench.cpp | 92.9, 424 | 224.2, 7,056 |
| spdlog, SIGTERM driver | 68.5, 382 | 217.1, 5,630 |
| CTPL, bench.cpp | 10.4, 186 | 16.8, 199 |
| CTPL model | 6.3, 167 | 10.7, 182 |
| g3log | 27.2, 200 | 38.2, 497 |
| ferret | 2.8, 148 | 2.9, 148 |
| dedup | 2.7, 141 | 2.7, 141 |

The points-to analysis runs once per candidate class. Once the outside's
set grows to "anything", (f) is decided and solving stops; on spdlog that
happens late, so it saves little (231.4 s and 231.0 s before the stop,
224.2 s and 217.1 s with it, memory unchanged). On spdlog the analysis
costs 2.4 to 3.2 times main's compile time and up to 7 GB. Since the stop
leaves the sets incomplete, the (a) check of a refused spdlog no longer
runs, and its second remark of an earlier run of this branch (a cast in
`spdlog::pattern_formatter::clone`) is not printed.
