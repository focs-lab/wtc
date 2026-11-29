# Which real programs' queues lift, 28 November 2026

**Untimed; verdicts only.** On 28 Nov 2026 `wtc-cc --lift` did not lift
spdlog's queue: the remark said that "the global stdout, which is only
declared here, may hold it", or, for `benchmarks/apps/spdlog/bench.cpp`,
`_ZSt15__once_callable`. This note records when that began, why, the
verdict of every lifted build of the applications under
`benchmarks/apps/` on main, and an experiment that stopped treating that
global and four others as roots and lifted nothing.

Everything ran on a-p13 in the evaluation's container (Ubuntu 24.04),
given processors 20-39 and 60-79, builds at 10 jobs. "main" is 333ce3c.
"The experiment" is 760c912, "mlir: Follow the system's stream and
call_once globals", kept on the branch `archive/lift-system-globals-v1`
and not in main: its escape analysis no longer takes `stdin`, `stdout`,
`stderr`, `std::__once_callable` and `std::__once_call` for roots when
the system's headers declare them and no linked file defines or names
them. The applications are at their pins: spdlog v1.14.1 (27cb4c7),
CTPL 437e135, g3log 2.6.2 (f7014e4), PARSEC 2e492f7.

## When

The SIGTERM driver is the 24 Nov 2026 demonstration's program
(`sigdemo_spd.cpp`, not in this repository: logging threads on one
async logger over spdlog's headers, and a SIGTERM handler that logs
through the same logger), built as that demonstration built it, `-O2 -g
-DNDEBUG -std=c++17`.

| commit | spdlog, bench.cpp | spdlog, SIGTERM driver | CTPL, bench.cpp |
|---|---|---|---|
| 819af01 (6 Nov, the closed world shared; types decide it) | lifted | lifted | lifted |
| f6c1200 (the closed world based on escape analysis, PR #67, in main since 23 Nov) | refused: `_ZSt15__once_callable` | refused: `stdout` | refused: `_ZSt15__once_callable` |
| 333ce3c (main) | refused: `_ZSt15__once_callable` | refused: `stdout` | refused: `_ZSt15__once_callable` |

So f6c1200 began it. g3log lifted on 30 Oct 2026
(`../2026-10-30-lift-attribution/verdicts.txt`); 819af01's and
f6c1200's `wtc-cc --unity` refuse to build its files as one ("a file
means something else in the unity than compiled apart"), so neither
lifts it, and main, which compiles them apart, refuses it by "the global
`_ZSt4cerr`, which is only declared here, may hold it". CTPL's wait
(docs/lifting.md, "Lifting a wait") lifts on main: "locked wait cv in
ctpl::thread_pool lifted".

## Why

The escape analysis is a unification-based points-to analysis
(`EscapeAnalysis.h`). `diagnostic.patch` applies to 760c912 and adds four
switches (environment variables) that print what the analysis computed;
it ran on the CIR `wtc-cc --keep` wrote for main's builds of the two
drivers, and its output is `diagnostic.txt`:

- `WTC_ESCAPE_CLASS`: the class of the values that may carry the queue's
  address, before any root is joined (with `WTC_ESCAPE_NO_FIELDS` set,
  which leaves the analysis as it is; the roots do not change this
  class). It points to itself, and it holds 48,429 of the module's values
  in 4,606 functions and 514 types with bench.cpp, 41,798 in 4,011
  functions and 465 types with the SIGTERM driver: the loggers, the sinks
  and their formatters, fmt's buffers, strings, threads, maps,
  `std::promise`'s state. Whatever any of them holds is one class with
  the queue. The default logger's console sink (`ansicolor_sink`, whose
  constructor has 134 values in the class) keeps the `FILE *` it is
  built with, `stdout`, in a member; `std::promise`'s state hands itself
  to `std::call_once`, which keeps the closure's address in
  `std::__once_callable`. The remark names the first root, in the
  module's order, that joins the class to the outside, and those two
  come first; neither is the cause.
- `WTC_ESCAPE_ROOTS`: every root that alone reaches the class. With the
  experiment's five globals no longer roots, 1,694 remain with bench.cpp
  (763 different remarks) and 1,408 with the SIGTERM driver (669): calls
  of functions with no body here, libstdc++'s exception and locale
  destructors, `syscall`, `sigemptyset`. These two counts are from full
  `wtc-cc --lift` runs of the experiment (`lift-fix-*.log` in
  `diagnostic.txt`).
- `WTC_ESCAPE_NO_FIELDS` unset (the patch's default): a second
  experiment, not sound, that keeps each member step of a record apart (a
  class per field) instead of joining it with the record's;
  `WTC_ESCAPE_STRINGS` also stops libstdc++'s string functions from
  joining their arguments with what they point to. The class still holds
  39,580 values with bench.cpp and 35,548 with the SIGTERM driver (39,480
  and 35,459 with both), with 1,280 and 1,123 roots that alone reach it.
  Field insensitivity alone does not explain the merge; which of the
  casts, the functions of the system's headers linked once for all their
  callers and the virtual calls joins it was not found.

## The verdicts

`verdicts-main.txt` (main) and `verdicts-fix.txt` (the experiment): the
lifted build of each application only, as its `build.sh` makes it
(bench.cpp for spdlog and CTPL, g3log's eight files and its performance
test, ferret's and dedup's files that hold the queues, the threads and
main, with the rest of each built as `build.sh` builds it), and the
SIGTERM driver.

| program | main | the experiment |
|---|---|---|
| spdlog, bench.cpp | refused: "the global `_ZSt15__once_callable`, which is only declared here, may hold it" | refused: "`wtc_bench::perf_session::perf_session` hands a value that may point to it to `syscall`, which has no body here" |
| spdlog, SIGTERM driver | refused: "the global `stdout` ..." | refused: "`on_term`, whose address may reach code the pass does not see (main hands a value that may point to it to `sigemptyset` ...)" |
| CTPL | refused: "the global `_ZSt15__once_callable` ..." | refused: "main hands a value that may point to it to `getrusage`, which has no body here" |
| g3log | refused: "the global `_ZSt4cerr` ..." | the same |
| ferret | lifted | lifted |
| dedup | refused: (a) "the global `conf`, which a file linked with this one names, may hold it"; (d) "`queue_terminate` ends the program when ..." | the same |

The experiment changes no verdict, so it is not in main. On main the
reduced models of spdlog and g3log under `test/Integration/Lifted/` lift
and CTPL's is refused, as their tests expect (`ninja check-wtc` on
333ce3c, 28 Nov: every one of main's 542 tests passes).
