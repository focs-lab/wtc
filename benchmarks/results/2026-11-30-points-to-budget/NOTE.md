# The points-to analysis's work budget, 30 November 2026

**UNTIMED.** The verdicts and the work counts are the point. The compile
times and peak memory below are single runs on a shared host, not
benchmark legs.

The closed world of lifting (conditions (f) and (a), `docs/lifting.md`)
asks the points-to sets of `mlir/include/WTC/Transforms/PointsTo.h`, which
on spdlog's two programs took about 220 s and up to 7.2 GB per lifted
build (`../2026-11-30-lift-coverage-pointsto/`). The lifting passes now
give the analysis a work budget (option `work-budget`): spent, solving
stops and the class is refused. This note chooses the default.

The builds are those of `../2026-11-30-lift-coverage-pointsto/NOTE.md`,
the seven programs, on a-p13 in the evaluation's container (Ubuntu
24.04), processors 20-39 and 60-79, a 16 GB memory cap, one build at a
time:

- "main 0e47ee7": before the points-to analysis (from that note);
- "main 12e93f3": the points-to analysis, no budget;
- "budget": the branch `escape-budget`, default 200,000,000.

## What to count

A step is a constraint applied to a location (`Stats::applied`) or a
location passed along a copy edge (`Stats::propagated`); the budget counts
their sum. Both are the same on every run of one module. `work-counts.txt`
has them per query, measured on 12e93f3 with no budget and a probe that
printed them (not committed), with the query's wall time. The sum tracks
the time better than either part: 36 to 57 ns a step on the three large
queries (spdlog's two, g3log), against 99 to 824 ns for `applied` alone
and 37 to 87 ns for `propagated` alone.

| program | steps (applied + propagated) | query, s | verdict without a budget |
|---|---|---|---|
| spdlog, bench.cpp | 1,898,764,924 | 67.7 | refused: the outside's set grew to "anything" (solving stops there) |
| spdlog, SIGTERM driver | 2,065,656,081 | 75.5 | refused: the same |
| CTPL, bench.cpp | 1,267,203 | 0.16 | lifted |
| CTPL model | 19,623 | 0.06 | lifted |
| g3log | 99,694,276 | 5.6 | refused: `kjellkod::Active::run`'s address (and (a)) |
| ferret | 3,261 | 0.01 | lifted |
| dedup | 12,105 | 0.02 | refused: (d) |

## The default

200,000,000 steps per class or struct:

- CTPL's `bench.cpp` needs 158 times less, the CTPL model about 10,000
  times less, ferret about 61,000 times less;
- g3log, refused for another cause, needs half, so its cause stays;
- spdlog's two programs spend it, and their cause becomes the budget.

## Verdicts

`verdicts-budget.txt`. Only spdlog's cause changed:

| program | main 12e93f3 | budget |
|---|---|---|
| spdlog, bench.cpp | refused: the sets grew past their bound | refused: "the points-to analysis spent its work budget of 200000000 steps (the option work-budget) before its sets were complete" |
| spdlog, SIGTERM driver | the same | the same |
| CTPL, bench.cpp | lifted | lifted |
| CTPL model | lifted | lifted |
| g3log | refused: (a) and (f), `Active::run` | the same |
| ferret | lifted | lifted |
| dedup | refused: (d) | the same |

## Cost

`wtc-cc --lift`, wall seconds and peak resident memory in MB (KB / 1000),
one run each:

| program | main 0e47ee7 | main 12e93f3 | budget | budget / 0e47ee7 |
|---|---|---|---|---|
| spdlog, bench.cpp | 92.9, 424 | 225.1, 7,225 | 97.8, 634 | 1.05x, 1.5x |
| spdlog, SIGTERM driver | 68.5, 382 | 219.6, 5,766 | 83.7, 1,159 | 1.22x, 3.0x |
| CTPL, bench.cpp | 10.4, 186 | 16.2, 204 | 16.1, 203 | |
| CTPL model | 6.3, 167 | 10.7, 185 | 10.7, 185 | |
| g3log | 27.2, 200 | 37.9, 509 | 37.9, 508 | |
| ferret | 2.8, 148 | 2.7, 152 | 2.7, 151 | |
| dedup | 2.7, 141 | 2.7, 145 | 2.7, 144 | |

The 12e93f3 column is the run `cov-switch4` of that build; the 0e47ee7
column is `../2026-11-30-lift-coverage-pointsto/NOTE.md`'s. On spdlog the
query itself took about a third of the build's time with no budget (68 s
and 75 s of 225 s and 220 s); where the rest of the difference from
0e47ee7 went was not measured, but the budget removes it too.
