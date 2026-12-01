# spdlog's closed world, 1 December 2026: what the points-to analysis does

**UNTIMED.** Verdicts, work counts and the `explain` report; the work
counts are the same on every run of one module. Times, where given, are
single runs on a shared host, not benchmark legs.

Everything ran on a-p13 in the evaluation's container (Ubuntu 24.04),
processors 20-39 and 60-79, a 16 GB memory cap, one build at a time. The
spdlog builds are those of `../2026-11-30-lift-coverage-pointsto/`; the
query was run on the module `wtc-cc --lift --keep` hands the lifting pass,
with `--wtc-lift-locked-queues="rewrite=false work-budget=0 explain=true"`
(no budget, so that it runs to its end). The other programs' steps are
the `explain` line of their lifted builds (`WTC_LIFT_OPTIONS=explain=true`;
the default budget, which they do not reach).

## What the analysis did on main (9e97a97)

`explain-bench-main.txt`, spdlog's benchmark:

- 1,898,764,924 steps; 155,517 nodes and 44,132 locations;
- the outside's set was widened by the 4,096 bound when it held 6,862
  locations, after which solving stops ((f) is decided);
- 1,320 objects collapsed, 123 of them vtables, most by steps out of an
  object (`std::default_delete<...formatter>::operator()`), and 524 by one
  byte pointer's stride in `std::reverse_iterator<char const*>::operator*`.

An experiment (not committed) that left the outside's set unbounded ran
the query to its end (`experiment-outside-unbounded.txt`): 1,899,624,347
steps, almost all of them already spent at the early stop, and the
remarks "(f) ... a value its operations are handed is loaded from abi"
(the C++ ABI's tables, which the program's stores had reached) and "(a)
spdlog::pattern_formatter::clone makes a value that may point to it a
pointer to a function".

## Nothing written into the constants and the C++ ABI's tables

`analysis: Write nothing into constants and ABI tables`. Steps with no
budget (spdlog: `explain-*-readonly.txt`):

| program | main 9e97a97 | read-only constants |
|---|---|---|
| spdlog, bench.cpp | 1,898,764,924 | 1,425,887,324 |
| spdlog, SIGTERM driver | 2,065,656,081 | 1,853,397,785 |
| CTPL, bench.cpp | 1,267,203 | 1,059,106 |
| CTPL model | 19,623 | 19,623 |
| g3log | 99,694,276 | 71,306,213 |
| ferret | 3,261 | 3,261 |
| dedup | 12,105 | 12,105 |

main's are `../2026-11-30-points-to-budget/work-counts.txt`.

With the default budget no verdict changes (`verdicts-readonly.txt`):
CTPL's bench.cpp, the CTPL model and ferret lift; spdlog's two programs
spend the budget; g3log and dedup are refused for the causes they were.

A variant that also kept vtables defined here from collapsing (a location
standing for a whole table where it would collapse) left spdlog's steps
where they were (1,926,484,100 on the benchmark without the read-only
tables) and raised g3log's peak memory from 508 to 720 MB in one run
(`variant-vtables-apart.txt`); it is not kept.

## Where the work goes

`explain-bench-readonly.txt` and `explain-driver-readonly.txt`. The bound
first widens a parameter of `fmt::v10::detail::buffer<char>::append` on
the benchmark. 11,991 of its nodes (18,356 on the SIGTERM driver) hold
1,000 locations or more, 37.8 million locations held in all (58.1
million), and the largest sets, about 4,000 locations, are the byte
pointers of fmt's formatting and of libstdc++'s `std::copy`: each points
to the characters of every string, every `fmt::basic_memory_buffer` and
every `spdlog::details::async_msg`. The functions whose values hold the
most are fmt's (`format_float`, `do_write_float`, `parse_format_specs`,
`write_int`). Those sets come from analysing each of these functions once
for all its callers and each class's member functions once for all its
objects: what one caller's buffer holds, every caller's does.

## The solver's own waste

What the solver did, against what its final sets need, on the SIGTERM
driver (`experiment-driver-lower-bounds.txt`, an experiment on the
read-only build of vtables alone, which left the outside unbounded so as
to run to the end): the constraints were applied 763,460,211 times where
the final sets, each applied once to each constraint of its node, come to
50,252,133, and locations were passed along edges 1,211,078,495 times
where each edge's final set comes to 214,715,640. A node of a large cycle
was merged many times, one node at a time, and each time the cycle's
whole set went again to its whole, growing list of constraints.

`analysis: Pass on at a merge only what each side lacks` hands each side
only what the other had passed on (`explain-*-merge.txt`):

| program, no budget | read-only constants | merges |
|---|---|---|
| spdlog, bench.cpp | 1,425,887,324 steps | 184,722,835 steps; 72 s, 7.4 GB |
| spdlog, SIGTERM driver | 1,853,397,785 steps | 302,469,768 steps; 43 s, 4.1 GB |

(the query alone, with `explain`, `/usr/bin/time`). The memory was the
set of pairs a copy had made, 168,030,644 on the benchmark
(`explain-bench-merge.txt`, "copied pairs"). `analysis: Pair each copied location once,
without a set` (`explain-*-pairs.txt`): the benchmark's query takes 1.3 GB
(49 s), the SIGTERM driver's 1.2 GB (32 s), the steps the same.

What was checked: every constraint holds of the solution (the solver's
own check, `wtc-pointsto-check fuzz`, random constraint systems checked
against every constraint, finds no violated constraint in seeds 1 to
60000, `solver-check.txt`), and the whole module's sets (`--wtc-points-to` with no bound) of
CTPL's two programs, ferret's and g3log's modules, by the read-only build
and by the build with both changes, compare equal as sets (16 modules).
Sets may differ only where an object collapses in one order of solving
and not in another, an effect of the order that main has too. A
review of 1 Dec 2026 found that the first change, as first written, lost
the delta of a node merged away while being passed on (a narrower form of
which main had too); the fix before both changes passes it on, and the
comparison and the check were run again with it (`solver-check.txt`).

With the default budget, the copies now ran so much further within it
that spdlog's benchmark took 167 s (`cost-solver.txt`, "solver-t1"): the
work copies do, a pair at a time and a byte at a time, was not counted.
`analysis: Count the scanning of copies as work` adds the pairs copied and
the bytes a copy or a range scans to the steps (`explain-*-scanned.txt`,
`cost-solver.txt`):

| program | steps, no budget | main 9e97a97, default budget | with the three changes |
|---|---|---|---|
| spdlog, bench.cpp | 370,628,376 | 99.4 s, 635 MB; refused (budget) | 122.1 s, 941 MB; refused (budget) |
| spdlog, SIGTERM driver | 408,398,029 | 85.9 s, 1,160 MB; refused (budget) | 79.1 s, 487 MB; refused (budget) |
| CTPL, bench.cpp | 1,362,451 | 16.5 s, 204 MB; lifted | 16.5 s, 204 MB; lifted |
| CTPL model | 23,167 | 11.1 s; lifted | 10.9 s; lifted |
| g3log | 27,701,378 | 38.8 s, 509 MB; refused | 33.4 s, 254 MB; refused, the same causes |
| ferret | 3,543 | 2.7 s; lifted | 2.8 s; lifted |
| dedup | 17,522 | 2.7 s; refused (d) | 2.7 s; refused (d) |

(the two default-budget columns ran back to back; `verdicts-solver.txt`).
The default budget, 200,000,000 steps, is now 147 times what CTPL's
bench.cpp needs, about 8,600 times the CTPL model, 56,000 times ferret,
and 7 times g3log; spdlog's benchmark builds in 1.31 times main
0e47ee7's 92.9 s (before the points-to analysis) at 0.9 GB.

Run to its end, with no budget and the bound raised so that nothing is
widened (an experiment, `experiment-bound-16384.txt`), spdlog's queries
take 220 million (benchmark) and 304 million (SIGTERM driver) steps of
the old count, and both are refused by precision, not by the bound: "(f)
... a value its operations are handed is loaded from
`spdlog::details::console_mutex::mutex()::s_mutex` (collapsed), which code
the pass does not see may write", and "(a)
spdlog::pattern_formatter::clone makes a value that may point to it a
pointer to a function".

### Measured again with the review's fix

The numbers above were measured before the fix at the bottom of the
stack (`analysis: Pass a merged node's delta on to its successors`).
With it, at this commit (`cost-fixed.txt`, "t85"; `explain-*-t85.txt`; no
verdict changes):

| program | steps, no budget | default budget |
|---|---|---|
| spdlog, bench.cpp | 407,654,305 | 119.5 s, 909 MB; refused (budget) |
| spdlog, SIGTERM driver | 420,640,326 | 76.0 s, 485 MB; refused (budget) |
| CTPL, bench.cpp | 1,362,328 | 16.2 s, 204 MB; lifted |
| CTPL model | 23,167 | 10.9 s; lifted |
| g3log | 30,000,902 | 32.5 s, 255 MB; refused, the same causes |
| ferret | 3,543 | 2.8 s; lifted |
| dedup | 17,522 | 2.7 s; refused (d) |

The default budget is 147 times what CTPL's bench.cpp needs and 6.7
times g3log; spdlog's benchmark builds in 1.29 times main 0e47ee7's
92.9 s at 0.9 GB.

## A slot that moves its own pointer

On the benchmark, with the solver's changes, 515 objects collapsed at one
stride, in `std::reverse_iterator<char const*>::operator*`
(`explain-bench-t85.txt`, "collapsed by"): `*--tmp`, where `tmp` is a
local slot that the stride stores back into. Following the slot's
stores back to the slot ran out of depth, and the pointer was taken for
one the function had made by a reinterpretation, which collapses what it
strides over. `analysis: Follow a byte pointer's slot back to itself
once` takes a slot reached again from its own stores to hold what its
other stores put there (a member's value here, which came in, so the
stride walks the object instead of collapsing it); and, since the depth
no longer runs out there, it makes the check deny by default (a review
of 1 Dec 2026 built a select of two reinterpreted pointers that it took
for one that came in): any way of making the pointer the check does not
know counts as a reinterpretation.

`explain-*-slot.txt`, `cost-slot.txt`: no budget, spdlog's benchmark
needs 381,908,795 steps (the SIGTERM driver 401,245,752; 401,148,272
once the check also counts a slot whose address is taken as reinterpreted,
`explain-driver-slot-hardened.txt`), 1,071 objects
collapse instead of 1,320 (1,101 instead of 1,118), and the most at one
site are now 448 at a stride in `fmt::v10::basic_memory_buffer<unsigned
int, 32>::grow`. The bound first widens `fmt::v10::detail::buffer<char>::
append`'s `begin`. With the default budget no verdict changes, and the
other programs' steps are the same; spdlog's benchmark builds in 103.2 s
at 0.6 GB, its SIGTERM driver in 77.3 s at 0.5 GB.
