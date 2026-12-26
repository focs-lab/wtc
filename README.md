<p align="center">
  <img src="docs/figures/banner.svg" alt="WTC, the Well-tempered Compiler for Multithreading: a compiler that knows what a queue is" width="100%">
</p>

<p align="center">
  <a href="#why">Why</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#results">Results</a> ·
  <a href="#what-is-there">What is there</a> ·
  <a href="#building">Building</a> ·
  <a href="docs/mvp.md">Walkthrough</a> ·
  <a href="docs/evaluation.md">Evaluation</a>
</p>

**WTC**, the Well-tempered Compiler for Multithreading, teaches the compiler
what a concurrent data structure *is*, so that it can pick the
implementation the program actually needs.

A library queue cannot know that only one thread ever pushes to it. It must
assume the worst and pay for every case. WTC lifts calls into a thin shim
library up to first-class operations of an MLIR dialect, proves which
threads touch each object and how, and lowers back down to an
implementation chosen for this program rather than for the general case.
Whatever it cannot prove keeps the general implementation. What it takes for
granted, and the kinds of valid programs it is known to get wrong, are in
[`docs/audit.md`](docs/audit.md).

| | |
|:--|:--|
| **11×** | the queue the compiler picks for one producer and one consumer, its tag set by hand in this benchmark, against the program as written, geometric mean over sizes and allocators (5–27×); within 16% of the expert rings, which taken by hand give 13×. Both sides are this project's queues. In whole programs most of the gain is the faster queue and not the proof: of spdlog's 2.46×, the topology is 1.02× ([W1](#the-queue-alone), [applications](#applications)) |
| **6.6× · 1.7×** | what each fact buys through the shim: the topology 6.6× (one producer and one consumer instead of the general queue), and on top of it the proof that the consumer only borrows 1.7× in code written against the `shared_ptr` API (a loss at 256 bytes); 6.6 × 1.7 ≈ the 11× above ([W1](#the-queue-alone), [ablation](#what-each-fact-buys)) |
| **= by hand** | on a pipeline the compiler's build is byte for byte the hand-tagged one, 1.8–1.9× the program as written ([W3](#a-pipeline)) |
| **0 of 48 wrong** | verdicts in the table of 30 Oct 2026, over 18 distinct queues of the examples, the workloads and two PARSEC programs in several builds; from before files were linked as CIR modules (`wtc-link`, 23 Nov) and before the points-to closed world (30 Nov), and not rerun. It does not show the analysis sound: a review on 23 Dec found valid programs it got wrong ([reach](#reach)) |
| **2.2× · 2.9×** | compile time against the same clang on W7 and W3 (26 Dec 2026, a busy machine), for code 1.0% and 2.1% larger ([cost](#cost-and-safety)) |

## Why

<p align="center">
  <img src="docs/figures/cost.svg" alt="What one element costs: the general-purpose queue makes one allocation, one free and three atomic read-modify-writes; the SPSC ring one allocation and one free; the inline ring none" width="100%">
</p>

A general-purpose concurrent queue is correct for any number of producers
and consumers, and pays for all of them on every element: here each side
takes its cell with an atomic read-modify-write on a counter the other
threads of its side share, and the API hands the element out in a freshly
allocated `shared_ptr`. A program with one producer and one consumer needs
none of the shared counters: a ring, where the producer writes a slot and
publishes a count with one store. And if the consumer keeps nothing it
pops, the element can be moved into the consumer's own frame, with no
allocation at all. Through
the shim, the ring for one producer and one consumer is worth about six
and a half times the general-purpose queue (6.6×, geometric mean over
sizes and allocators), and not allocating another 1.7× (a
loss at 256 bytes, 0.86×) ([W1](#the-queue-alone)). (Both were measured
while the element was lent in the ring's slot, until 26 December 2026.)

Which of these is safe is a fact about the program, not about the queue,
and no single component holds it. The library is compiled once for every
caller and sees one call at a time. The compiler sees every thread and
every call, but a push is a call to a mangled symbol. A tag written by hand
is right on the day it is written, and nothing checks it when the program
changes. `docs/vision.md` and `docs/related-work.md` go further.

## How it works

```mermaid
flowchart LR
  src["C++ on the shim<br/>wtc::queue, wtc::mutex"] -->|"clang -fclangir"| cir["ClangIR"]
  cir -->|lift| dialect["wtc dialect<br/>push, try_pop, lock, …"]
  dialect --> facts["analyses<br/>threads on each side<br/>borrowed pops"]
  facts --> act["specialise<br/>batch · check"]
  act -->|lower| back["ClangIR to<br/>LLVM IR"]
  back --> bin["binary"]
```

`tools/wtc-cc` runs the whole pipeline on a source file. On
`examples/queue_example.cpp`, where `q1` has one producer thread and one
consumer thread and `q2` two of each, it says what it proved and what it
did about it:

```console
$ tools/wtc-cc --toolchain build-llvm examples/queue_example.cpp -o prog
remark: wtc: queue @q1: spsc (producers: 1, consumers: 1)
remark: wtc: queue @q2: mpmc (producers: many, consumers: many)
remark: wtc: queue @q2: many producers: 2 threads: producer2() started at queue_example.cpp:61:22, producer2() started at queue_example.cpp:62:22
remark: wtc: queue @q2: many consumers: 2 threads: consumer2() started at queue_example.cpp:63:22, consumer2() started at queue_example.cpp:64:22
remark: wtc: queue @q1: every pop only borrows its element (1 pop)
remark: wtc: specialised: constructor tag rewritten to spsc_inline
```

The rewrite itself is one constant: the tag passed to `q1`'s constructor,
from `generic` to `spsc_inline`. The shim's queue holds a union of its
implementations and switches on the tag, so nothing is generated, and the
result can be compared with what an expert would write. On the pipeline
benchmark it is the same binary. Where an operation acts on one queue known
to run the ring, the lowering calls an entry point of the shim that tests
the tag once and then holds the ring's own push or pop, small enough to
inline.

| Tag | Chosen when the analysis proves | Implementation |
|:--|:--|:--|
| `generic` | nothing, or many producers and many consumers | [`runtime/segment_queue.hpp`](runtime/segment_queue.hpp): array segments whose cells each side takes with one fetch-and-add, freed through hazard pointers |
| `spsc` | one producer thread and one consumer thread | [`runtime/spsc_ring.hpp`](runtime/spsc_ring.hpp): an unbounded wait-free ring, the element in its slot, handed out as a `shared_ptr` allocated by the consumer |
| `spsc_inline` | the same, and every pop only borrows its element | the same ring, the element moved into the consumer's frame: nothing allocated per element |
| `mpsc` | one consumer, many producers | the same segmented queue, its consumer's side unshared |
| `spmc` | one producer, many consumers | [`runtime/spmc_queue.hpp`](runtime/spmc_queue.hpp): segments the producer fills alone, their cells claimed by the consumers with a compare-and-swap |

The same facts drive two loop transformations in functions marked
`WTC_BATCH`, a loop of pushes published once per batch and a loop of
critical sections that holds its mutex across them, and two checks that
fail the build: a topology the program declares and its threads break, and
a function marked `WTC_LOCK_FREE` that can reach a blocking operation.
[`docs/mvp.md`](docs/mvp.md) walks through each with the command to run.
For a queue the build names, `wtc-cc --fuse` runs the consumer on its
producer's thread, with the program's own code unchanged, and lets it go to
its own thread where it must wait ([`docs/fuse.md`](docs/fuse.md)). It pays
where cores are short or far apart, and costs time where the consumer does
much for each element.
For a hot mutex the build names, the compiler also runs the critical
sections it proves cannot tell which thread runs them on a server thread
for the mutex while it is contended, and leaves the others as written
([`docs/delegation.md`](docs/delegation.md)).

## Results

The numbers come from six sets of legs. The 21 October legs are timed:
reserved cores of one Xeon w9-3495X, their SMT siblings offline, turbo off,
the rest of the machine quiet, ten repetitions, medians with bootstrap 95%
intervals; their program as written is the retired two-lock list. The
26 October legs are paired runs on a two-socket AMD EPYC 9115 whose
frequency is not fixed (`WTC_UNPINNED`, see `benchmarks/README.md`): five
repetitions with the variants interleaved, ratios taken within a
repetition, and the current general-purpose queue as the program as
written; they report ratios, not absolute speeds to compare across hosts.
The 27 October legs repeat the pool, W9, W2, W3 and the grain sweep the
same way on the runtime as it is now: the single consumer's pop of
26 October, the lock-free queue for one producer and the ring's gated
wait; the 28 October legs repeat the queue alone (W1), the ablation and
spdlog.
In them the allocator is a factor: each variant under glibc and jemalloc,
in W1 and the ablation also under tcmalloc, mimalloc and snmalloc, in W9
also under mimalloc and in the thread pool also under snmalloc,
since a queue that hands its elements over through the heap is measuring
the allocator as much as itself. The 24 and 26 November legs are timed
on the same Xeon as the 21 October ones: a reservation of 24 cores
(processors 4 to 27), their SMT siblings offline, turbo off, 1.90 GHz on
every run, ten repetitions, each run a fresh process; they measure the
delegation of LevelDB's mutex, CTPL's lifted wait, and the progress
runtime against main; the 29 November legs, timed the same way, measure
the runtime's fix for a hazard record a thread finds its own. Each figure
below names the leg it is
drawn from: the queue alone from the 28 October leg, batching from the
26 October one, latency, the pipeline, its grain and many threads from the
27 October ones (under glibc), coarsening from the 21 October one,
delegation and the lifted wait from the 24 November ones, the progress
runtime from the 26 November one.
The October legs ran before the runtime changes of 30 October to
26 November: since PR #59 every push and every batch's publish notifies
the queue's waiter, and PR #72 changed the hazard records, retiring, the
single consumer's step over cells taken out of order and nested pushes;
PR #68, #69 and #71 add the delegation server and a wait whose loop is
the caller's. The 26 November leg measured #72 against main of
25 November on 22 cells of W1, W9, W10, W11 and the bounded queue
([`2026-11-26-progress-rt`](benchmarks/results/2026-11-26-progress-rt/NOTE.md));
no timed leg compares the queues before and after #59, and the other
October figures were not rerun. Older still, not repeated since the
single consumer's pop and the lock-free queue for one producer of
26 October and the ring's gated wait of 27 October: the queue on SMT
siblings (W1smt, 21 October), fusion (its pipeline is the ring, built
before the gate), batching (W7, the rings before the gate), PARSEC's
ferret and dedup, the compile cost, and coarsening (W8).
The baselines are the ones the concurrent-queue literature measures
against:

- **B0**, the program as written: the shim's general-purpose queue, since
  22 October the segmented queue described under
  [Many threads](#many-threads); the 21 October legs ran against the
  two-lock list it started as, kept as `orig_generic`;
- **B1**, general-purpose libraries: oneTBB, moodycamel ConcurrentQueue
  (CQ), Boost lock-free and `std::mutex`, and in W9 the queues the
  lock-free queue literature measures against, from the LPRQ paper's
  artifact: LCRQ, LPRQ, LSCQ and the fetch-and-add array queue (oneTBB
  only in the 21 October legs: the second host has none);
- **B2**, expert single-producer queues: rigtorp's, moodycamel
  ReaderWriterQueue (RWQ) and Boost spsc;
- **B3**, the same source with its tags written by hand.

[`docs/evaluation.md`](docs/evaluation.md) has the questions, the method
and the threats to validity. The raw runs, a summary and a note per leg are
under [`benchmarks/results/`](benchmarks/results/) (the fourteen legs of
September have no note), and
`benchmarks/scripts/readme_figures.py` redraws every figure below from them.

### Reach

Every queue in the examples, the compiler-built workloads, and PARSEC's
ferret and dedup in nine configurations, ported to the shim and, for
ferret, lifted from PARSEC's own sources, against the topology a reader
sees in the source:

| Queues | Exact | Conservative | Refused | Wrong |
|:--:|:--:|:--:|:--:|:--:|
| 48 | 36 | 12 | 0 | **0** |

The 48 rows are 18 distinct queues: nine in the project's own programs, five
in ferret and four in dedup, those two in nine builds between them. Eleven
of the 36 exact verdicts are many to many, which an analysis that always
answered "many" would get right too. The table bounds nothing outside it:
on 23 December a review found valid programs whose queues the compiler
specialised wrongly, so that they hung, crashed or lost elements. They are
fixed, and what is still open, in the lifting above all, is in
[`docs/audit.md`](docs/audit.md) ("Still open"). A sweep of 366 generated programs now looks for more
(`tools/verdict-sweep`). None of them is in the table, nor are spdlog, CTPL,
g3log and the thread pools.

Of the 25 that a reader would call single-producer single-consumer, 19 are
proved so. dedup keeps its queues in arrays indexed at run time; the
analysis counts each array as one queue, every element together, which
holds for each element and is exact on dedup, where every element of an
array has the same threads. What stops the 12 that are not exact: threads
started from a function that only another file calls (dedup, 10,
conservative; exact once `main` is in the same file), and two stages of
the lifted ferret whose counts are globals the program never changes from
one, counted per iteration of PARSEC's thread pool's loop and chosen at
run time (2, conservative). ferret's loader, whose push from inside a
recursive directory scan was refused until 30 October, is now exact. The
table, with the analysis's own account of each verdict, is
[`benchmarks/results/2026-10-30-reach/TABLE.md`](benchmarks/results/2026-10-30-reach/TABLE.md).

### The queue alone

<p align="center"><img src="docs/figures/w1.svg" alt="W1 throughput by element size" width="100%"></p>

One producer and one consumer, on two cores, on the current runtime. The
queues of W1, W2 and W9 sit behind an adapter that sets their tags by hand:
"the compiler's queue" is the one whose tag the compiler would write, and
that it writes it is shown by the builds of the [pipeline](#a-pipeline) and
the [applications](#applications), not here. Against the program as written
the compiler's queue is 11× (geometric mean over three sizes and five
allocators, 5.1–27×; 25× at 8 bytes, 10× at 64, 5.6× at 256), and 10.7×
moodycamel's ConcurrentQueue, the best general-purpose library of those
measured. The program as written runs at 0.94× that library here, but its
consumer allocates each element where the library's producer does; on equal
terms it is further behind ([ablation](#what-each-fact-buys)). Against the
expert rings it is within 16%: 0.84× rigtorp's in the geometric mean,
behind at 8 bytes (0.49–0.78) and 0.87–1.30× at 64 and 256 (ahead under
glibc only), and 2.3× moodycamel's ReaderWriterQueue. What holds it back is
the shim: the bare ring, lending its elements as the shim then did, is 1.45×
rigtorp's, and keeps 0.59× of that through the shim. Moving the element out
instead of lending
it runs about as fast (0.96×) and needs no proof; since 26 December the
pop the compiler proves does the same, into the consumer's frame, and
these numbers have not been taken again
([`2026-10-28-eval-w1`](benchmarks/results/2026-10-28-eval-w1/NOTE.md)).
On 26 October, before the ring's gated wait, it was 10× and 0.87×; most of
the difference is the program as written at 8 bytes under glibc, which
runs at 50 or at 16–21 M elements a second depending on the run, and was
at 50 in four of five repetitions then and in one now
([`2026-10-26-eval-w1`](benchmarks/results/2026-10-26-eval-w1/NOTE.md)).
Against the two-lock list (21 October) the compiler's queue was 18–58×.

### What each fact buys

The ablation runs the runtime's queues directly, each fact on its own and
both together, on the current runtime. Over the program as written
through the shim, the step from the general queue to the single-producer
ring with the element moved out is 18× on the hand-over (geometric mean,
5.3–54): the topology alone 8.4×, and moving the element out instead of
popping a `shared_ptr` 2.1× (a loss at 256 bytes, 0.90×). Moving it out
needs no proof (`try_pop(T&)`); the proof that the consumer only borrows
buys the same step for code written against the `shared_ptr` API, 1.7×
in W1 (3.9× at 8 bytes, 1.5× at 64, 0.86× at 256). Against moodycamel
holding the element by value, so that nothing is allocated on either
side, the topology still buys 9.0× (25× at 8 bytes, 3.3× at 256). On equal
terms the general queue is behind moodycamel's: 0.69× (0.36–1.14) with the
producer allocating in both, 0.48× by value, behind in all 15
configurations. Where the producer has to allocate, the topology alone buys
3.2×. Against
a queue that allocates every element on the heap the diagonal is 24×, and
no allocator closes it
([`2026-10-28-eval-ablation`](benchmarks/results/2026-10-28-eval-ablation/NOTE.md);
on 26 October, before the ring's gated wait, 17×, 8.3× and 2.0×:
[`2026-10-26-eval-ablation`](benchmarks/results/2026-10-26-eval-ablation/NOTE.md)).

### Latency under load

<p align="center"><img src="docs/figures/w2.svg" alt="W2 p99 latency against offered load" width="100%"></p>

The producer sends on a schedule and latency counts from each element's due
time, so a queue that falls behind shows its backlog. On the segmented
queue every queue measured keeps up through the sweep, 10 M elements a
second, except moodycamel's ConcurrentQueue, which falls behind there (the
program as written, on the two-lock list of 21 October, fell behind at 1
M/s). At every rate the runtime's ring, bare or through the shim, has the
shortest median measured, 106-112 ns against 132-143 as written and
144-157 for rigtorp's ring, and the compiler's queue a p99 below the
program as written's (0.37× at 1.4-10 M/s, 0.84× at 1
M/s, 0.70× from 0.5 M/s down) and level with rigtorp's (0.83-0.96×; this
leg was not quiet, and that ratio moves with the repetition)
([`2026-10-27-eval-w2`](benchmarks/results/2026-10-27-eval-w2/NOTE.md)).
The p99.9 does not follow under glibc at 3.3 to 10 M/s: 62-171 µs, against
5.8-15 as written and 61-154 for rigtorp's ring, which has the same tail.
Under jemalloc and mimalloc it is 0.48-0.90× as written at those rates. At
1.4 and 2 M/s it is 0.68-2.40× across the three, from 1 M/s down 0.75-1.33×;
the cause is not isolated.
The 26 October leg, before the ring's consumer gated its wait for a batch
on a streaming producer, had the ring waiting from 1.4 M/s (median 600-850
ns, p99 2.8 times rigtorp's) and a p99 of 1.15 µs at 1 M/s
([`2026-10-26-eval-w2`](benchmarks/results/2026-10-26-eval-w2/NOTE.md);
the gate's paired A/B is
[`2026-10-27-ring-gate-ab`](benchmarks/results/2026-10-27-ring-gate-ab/NOTE.md)).

### A pipeline

<p align="center"><img src="docs/figures/w3.svg" alt="W3 pipeline throughput" width="100%"></p>

Three stages, two queues, 64-byte records. From the unmodified source the
compiler builds exactly what the best hand-written tags give: 1.90× the
program as written under glibc and 1.81× under jemalloc, with no
allocation per record where the program as written makes two (830 cycles a
record against 2,476). Its p99 is 0.27-0.29 µs at every offered rate from
0.5 to 4 M records a second, against 0.33-2.8 for the program as written,
and its p99.9 2.0-6.2 µs against 3.8-11.0.
The libraries' queues run in a second program, the same three stages behind
an adapter, built by another compiler and with a sink that copies each
record, so the two groups of the figure do not compare: in that program the
shim's inline ring moves 12.4 M records a second, behind rigtorp's ring at
14.05 (0.88×), ahead of moodycamel's ReaderWriterQueue at 11.3 and 2.3× its
ConcurrentQueue, and its p99 is level with the expert rings' (0.29-0.31 µs
against 0.30-0.32)
([`2026-10-27-eval-w3`](benchmarks/results/2026-10-27-eval-w3/NOTE.md)).
Before the ring's gate it was 1.06-1.96 µs from 1 M/s
([`2026-10-26-eval-w3`](benchmarks/results/2026-10-26-eval-w3/NOTE.md)).
Against the two-lock list (21 October) it was 9.0×.

### Where the gain goes

<p align="center"><img src="docs/figures/grain.svg" alt="Speed-up against the grain" width="100%"></p>

The same pipeline with each stage's work swept from nothing to 16384
rounds, about 0.32 ms a record. The program as written pays an almost
constant extra per record for its two general-purpose queues, so the
speed-up follows
(t + c) / t. With the current general-purpose queue c is about 0.04 µs:
1.90-2.06× with no work, 1.16-1.19× at 0.27 µs a record, 1.04× at 1.1 µs,
nothing measurable from about 5 µs; the gain is above 10% only while a
stage takes under about 0.5 µs
([`2026-10-27-eval-w3grain`](benchmarks/results/2026-10-27-eval-w3grain/NOTE.md);
the same as before the ring's gate, `2026-10-26-eval-w3grain`).
Against the two-lock list (21 October) c was 1.1–1.6 µs and the threshold
about 10 µs. PARSEC's ferret and dedup sit far to the right, which is why
they gain nothing ([applications](#applications)); the programs that gain
are fine-grained ones.

The other end of the same axis is a pipeline that should not be one: three
stages fused into one loop on one thread against three threads joined by
rings (W12). Fused is faster below about 18 ns of work a stage, up to 33×
with no work, where the pipeline is bound by its two hand-overs; from about
100 ns the pipeline wins 2.5–2.7× on its three cores
([`2026-10-26-eval-fusion`](benchmarks/results/2026-10-26-eval-fusion/NOTE.md)).
Fusion, like coarsening below, is a transformation whose legality is not
its profitability; both need an estimate of the work between the operations
they remove.

### Batching

<p align="center"><img src="docs/figures/w7.svg" alt="W7 throughput and delay against the batch size" width="100%"></p>

Publishing a loop's pushes once per batch would pay only where a push takes
a lock, and none of the runtime's queues does any more: batched over plain
is 1.00× at every K from 1 to 1024, on the general-purpose queue and on
both rings, since the segmented queue reserves a batch of cells with one
atomic and the rings publish with one store. The compiler's batching
matches batching written by hand at every K. The price is delay: with no
flush on idle, an element at light load waits for its batch to fill, 33 µs
at K = 64 ([`2026-10-26-eval-w7`](benchmarks/results/2026-10-26-eval-w7/NOTE.md)).
Against the two-lock list (21 October), whose push took a mutex, the gain
was 1.8×.

<p align="center"><img src="docs/figures/w8.svg" alt="W8 speed-up against the work between sections" width="100%"></p>

Holding a mutex across 64 critical sections is 11–12× faster when nothing
happens between them. With work between sections the batched loop does
that work under the lock, so it turns into a loss somewhere between 100 and
500 ns, sooner with fewer threads, and it costs fairness: Jain's index
falls to 0.59 at eight threads. Legal is not the same as profitable, so the
compiler now estimates that work: it counts the operations of one
iteration outside the critical section in the CIR, turns the count into
nanoseconds with a constant for the class of host, and holds the mutex only
under the crossover W8 measured on that class for the threads that take it
(the dashed lines: where W8 stops being batched, 152 ns of work with two
threads or a count it cannot make, 245 ns with four to eight). On W8
rebuilt with its work visible to the compiler it batches at 0–100 ns and
refuses at 200 and 500, where it runs 1.15–2.16× the batched loop
([`2026-10-28-w8-cost`](benchmarks/results/2026-10-28-w8-cost/NOTE.md),
untimed). The crossover is the host's as much as the program's: on that
Cascade Lake host batching already loses from about 50 ns with four and
eight threads, so the host has a class of its own, with which W8, its
threads uncounted, is batched there only up to about 45 ns of work
([`decisions/0006`](decisions/0006-when-coarsening-pays.md)).

### Many threads

<p align="center"><img src="docs/figures/w9.svg" alt="W9 throughput of the general-purpose queues and of the mpsc and spmc substitutes" width="100%"></p>

Where both sides are many the compiler keeps the general-purpose queue,
the segmented queue every unproved queue keeps, and it is no longer the
weak link: 7.9× the two-lock list it replaced (2:2 to 8:8), 1.7× moodycamel's
ConcurrentQueue and 1.6× LCRQ with producers and consumers on their own
threads (geometric means over shapes and allocators, paired; least at
8:8). In the pairwise workload of the lock-free queue literature, where
every thread pushes and then pops, it trails LCRQ, LPRQ and the
fetch-and-add array queue from four threads on (0.69–0.84× by thread
count). Every row
here allocates once per element, the shim on the consumer's side, the
libraries on the producer's, which favours the shim: by 1.37× with one
producer and one consumer ([ablation](#what-each-fact-buys)); other shapes
were not measured on equal terms.

Where one side is single the compiler substitutes the segmented queue's
single-consumer form for many producers or the lock-free queue for one
producer: 1.3× (0.98–2.08) and 4.6× (1.9–14) the general-purpose queue,
and 2.3× and 4.5× moodycamel's ConcurrentQueue. The first is mostly the 1:1
shape, where the compiler would pick the ring: 1.15× without it. The second
grows with the consumers, 2.1× with one, 5.0× with four and 14× with eight,
mostly because the general queue falls, from 14.9 to 2.1 M elements a second
under glibc (0.66× moodycamel's at eight); the queue for one producer itself
runs at 28.7 with one consumer, 45.4 with four and 29.1 with eight
([`2026-10-27-eval-w9`](benchmarks/results/2026-10-27-eval-w9/NOTE.md),
on the runtime with the single consumer's pop of 26 October and the
lock-free queue for one producer; the 26 October leg, on the ring whose
consumers took turns, had 2.2×, falling to 4.9 M elements a second at
eight consumers: [`2026-10-26-eval-w9`](benchmarks/results/2026-10-26-eval-w9/NOTE.md)).
Against the two-lock list (21 October) the substitutes were 2.5–4.0× and
2.0–2.9×; the general queue they replace got stronger.

A thread pool (W11: one submitter, 1 to 8 workers, tasks with a 16- to
256-byte capture and 0 to 1000 ns of work). With no work the lock-free
queue for one producer and the task held by value in its cell, instead of
a `std::function` allocated per task, give 5.5× the pool as written; at
100 ns of work 2.7×, at 1000 ns 1.09× (2.5×, 0.81–26, over all 108
configurations). The topology alone is 2.25× on tasks in the cell and
1.70× on heap tasks, and no longer a loss anywhere that matters: at eight
workers and 1 µs tasks it is 1.00× on both (7.5 and 6.9 M tasks a second
against an ideal of 8), with one configuration of 108 below 0.95 (heap
tasks, 0.89×). The leg's control drifted 12.9% and its absolute rates rose
18% over the repetitions; the ratios, taken within a repetition, stay
within 2.46–2.54 from one repetition to the next
([`2026-10-27-eval-pool`](benchmarks/results/2026-10-27-eval-pool/NOTE.md)).
On 26 October the ring whose consumers took turns under one spin lock lost
there, 0.51× on heap tasks and 0.85× in the cell, and at four workers and
100 ns, 0.72× and 0.81×
([`2026-10-26-eval-pool`](benchmarks/results/2026-10-26-eval-pool/NOTE.md));
the pool exposed the defect, and the replacement's untimed A/B on the
Intel host is
[`2026-10-26-spmc-ab`](benchmarks/results/2026-10-26-spmc-ab/NOTE.md).

### Applications

PARSEC's ferret (image similarity search) and dedup (compression with
deduplication), each a five-stage pipeline, ported to the shim's queues
and run on PARSEC's simlarge and native inputs. Seconds, medians of ten:

| | threads a stage | PARSEC | as written (B0) | compiler | by hand (B3) |
|:--|:--:|--:|--:|--:|--:|
| ferret | 1 | 3.45 | 3.47 | 3.47 | 3.45 |
| | 2 | 1.74 | 1.75 | 1.74 | |
| | 4 | 0.89 | 0.89 | 0.89 | |
| dedup | 1 | 20.97 | 21.16 | 21.14, 20.97¹ | 21.05 |
| | 2 | 10.86 | 11.02 | 11.02 | |
| | 4 | 5.65 | 5.76 | 5.76 | |

¹ with its queues as globals and its `main` in the same file.

The analysis does what a reader would. With one thread a stage it proves
ferret's five queues single-producer and single-consumer and makes them
inline rings (four of the five when the timings below were taken).
On dedup as written it counts each array of queues as one queue and stays
conservative where it must, and says why: the threads start in a function
that only another file calls (2 exact, 6 conservative). With `main` in the
same file it proves exactly the reader's topology, three inline rings and
the queue for many producers ([reach](#reach)). The timings below were
measured on 21 October, when dedup's queues were made globals to be proved;
all 230 runs compute PARSEC's output.

Neither program gets faster. A ferret query spends about 13 ms in its
stages and a dedup chunk about 57 µs, both far to the right of the knee
above, and every build is within 2% of the others; the port trails
PARSEC's own dedup by 1–2% at two and four threads, with or without the
compiler. The gain belongs to programs whose stages take a fraction of a
microsecond.

spdlog's asynchronous logger (v1.14.1) is one: logging threads hand each
message to the pool's worker through one queue, a message every few
hundred nanoseconds, and the analysis reads the pool as written, choosing
the single-consumer queue when it is built with one worker. On the
current runtime the compiler's build logs 2.46× the messages a second of
spdlog as released (geometric mean over 1 to 8 logging threads, three
message sizes and three allocators; 1.16–6.55×, faster in all 36
configurations) and makes the p99 of a call 3.7× shorter and its p99.9 2.1×
([`2026-10-28-eval-spdlog`](benchmarks/results/2026-10-28-eval-spdlog/NOTE.md)).
That release is not a current one: in 1.14 every message, the port's too,
carries a `std::promise`, which allocates, and 1.15.0 (November 2024) took
it out. No later version is measured, so 2.46× says nothing of them.
Nearly all of it is the general-purpose queue the port gets without any
proof, 2.53× a control that keeps spdlog's queue and only waits the way
the port does. The topology adds 1.02×: 1.03–1.04× from four logging
threads, 0.98× at one, where the single-consumer queue's changes of 26
and 27 October (the pop past an unfilled cell, the gated batch wait) cost
what it saves; it was 1.08× there before them.

Two thread-pool libraries as they are used, ThreadPool (2014) and
BS::thread_pool (v5.1.0), are ported the same way: the pool's task queue
becomes the shim's, and nothing else changes shape. With the main thread
submitting, the analysis reads both as a reader does, one producer and
many consumers, and its choice equals the hand declaration. ThreadPool
starts its workers in a counted loop in its constructor, so the tag is
chosen when the pool is built (spsc with one worker); BS::thread_pool's
loop counts to a member in another function, so its queue is spmc at
every size. With one submitting thread the compiler's builds run about
2.2× the libraries as released, 2.24× and 2.18× (geometric means over 1
to 8 workers and 0 to 10 µs of work a task; 0.99–6.25×), and that is two
factors: the runtime's general queue, the port built with
`--no-specialize`, about 1.9× (1.90× and 1.93×), times the topology the
compiler proves, 1.17× and 1.12× (up to 1.56× at eight workers and short
tasks). The general queue's share is in turn the port's lock-free queue
against the library's locked one, both waiting the same way, 1.7×, and
waiting by spinning instead of sleeping, 1.1×: the ports' workers spin
and then yield where the libraries' sleep, which costs a core the leg
does not count; the shim's blocking pop would let them sleep, and the
ports do not use it yet. With four submitting threads
the general queue stays (1.00×), and BS::thread_pool's port loses at one
worker, 0.79–0.92×, where the library as released is at its fastest. The
leg is untimed, on one socket of a two-socket Xeon Gold 6230, and
reports ratios within a round
([`2026-10-28-pool-libs`](benchmarks/results/2026-10-28-pool-libs/NOTE.md)).

The programs' own queues lifted without a source edit (docs/lifting.md)
got their ports' verdicts on 30 October, in builds of eb2e7e8 (ferret and
dedup of 9bee652): spdlog's queue was chosen when its pool builds it,
CTPL's was spmc with one submitter, each of ferret's five was chosen from
the counts main passes to PARSEC's thread pool, and dedup's, whose
batched pops several refine threads share, was spmc and mpsc where its
port built as one unit is. Since 31 October, after a review of the
lifting's faithfulness, dedup's is refused for its assertions, and until
23 November the real spdlog's queue lifted as the general-purpose one
(its overflow policy is read through `std::make_shared`'s control block,
which the analysis does not follow); the legs below are of the builds
before. **From 23 to 30 November (f6c1200 to #82, the closed world
decided by a unification-based escape analysis) only ferret's queue
lifted among the real applications.** spdlog's, CTPL's and g3log's queue
classes were false refusals of that analysis, which put the address of
spdlog's queue in one class with some 42,000 to 48,000 of the program's
values (untimed,
[`2026-11-28-lift-coverage`](benchmarks/results/2026-11-28-lift-coverage/NOTE.md)).
Since 30 November the closed world is decided by a directional,
field-sensitive, inclusion-based points-to analysis (`PointsTo.h`): CTPL's
`bench.cpp` and the CTPL model lift again, beside ferret, and g3log and
spdlog's two programs stay refused, each for a cause the remark names
(untimed,
[`2026-11-30-lift-coverage-pointsto`](benchmarks/results/2026-11-30-lift-coverage-pointsto/NOTE.md)).
The analysis has a work budget, counted in its own steps so that a
verdict never depends on a clock (the lifting passes' option
`work-budget`, 200,000,000 steps per class by default, 147 times what
CTPL's `bench.cpp` needs): spdlog's two programs spend it and are refused
for it, and their `wtc-cc --lift` builds take 103 s and 77 s at 0.6 and
0.5 GB, against 225 s and 220 s at 7.2 and 5.8 GB without a budget
(untimed, single runs,
[`2026-11-30-points-to-budget`](benchmarks/results/2026-11-30-points-to-budget/NOTE.md),
[`2026-12-01-spdlog-box`](benchmarks/results/2026-12-01-spdlog-box/NOTE.md)).
CTPL's pool's own wait still lifts on
main (untimed, 28 November): a condition variable and
mutex that serve only a wait for "a task, or stop" become the runtime's
eventcount, which the waiting thread takes without the mutex and a push
wakes only when a worker sleeps, with a policy chosen per wait from the
threads at its two ends (docs/lifting.md, "Lifting a wait"). Timed on
focs (24 Nov 2026, built at 7c74233, in which the escape analysis
already refused CTPL's queue class and only the wait lifted), the lifted
wait is 1.28–1.51× CTPL as released with
one submitter and 2 to 16 workers, 1.02–1.66× with four submitters, and
cuts a single task's round trip from 9 µs to 5 µs
([`2026-11-24-d5-wait`](benchmarks/results/2026-11-24-d5-wait/NOTE.md)).
Where the threads outnumber the processors the policy first yielded for
16 ms before parking, a budget chosen from one untimed cell; the timed
sweep found every shorter budget better and parking after the 4 µs pause
best, so that case now parks after the pause: 1.18–1.72× the original
there and 1.7–3.1× the 16 ms build from eight workers on
([`2026-11-24-d5-wait-releg`](benchmarks/results/2026-11-24-d5-wait-releg/NOTE.md)).
Parking at once wins by 1.06–1.37× where the queue never empties and
loses a single task's round trip by 1.5–2.6×, so the pause stays.
On the 30 October builds above
(eb2e7e8; ferret and dedup 9bee652), the lifted spdlog ran at 1.4–2.6×
spdlog as released, and against the same lifted source on the
general-purpose queue the compiler's choice added 1.08–1.20× to CTPL
with tasks of up to 1 µs and nothing at 10 µs, and nothing measurable to
spdlog, whose lifted queue was the bounded ring with the original's
exact capacity, where one consumer saves only an uncontended
compare-and-swap, or to ferret and dedup, which are coarse-grained
(0.97–1.03×; untimed, five rounds,
[`2026-10-30-lift-attribution`](benchmarks/results/2026-10-30-lift-attribution/NOTE.md)).
Of these builds, ferret's and CTPL's can be made on main: spdlog's queue
is refused (its analysis spends the work budget), and dedup's for its
assertions. g3log's queue lifted on 30 October too, but its queue class serves one object per sink
and is many to many, and ClangIR's build of it fails at run time.
All of these were timed before 26 December 2026, when each operation of a
lifted queue or wait got a barrier it had been missing
([`docs/lifting.md`](docs/lifting.md), "The order the mutex gave"), and have
not been timed since.

### Delegating a hot mutex

LevelDB's `db_bench readrandom`, its library and driver built through
ClangIR as one program, with the DB mutex named for delegation
(`wtc-cc --delegate leveldb::DBImpl::mutex_`): `DBImpl::Get`'s two
sections and `GetSnapshot`'s run on a server thread for the mutex while it
is contended, and on their own thread while it is free or lightly
contended, a choice the runtime makes as the program runs from what
waiting for the mutex costs ([`docs/delegation.md`](docs/delegation.md),
"Where a section runs").

<p align="center"><img src="docs/figures/d4a.svg" alt="LevelDB readrandom throughput against threads: as written, every section delegated, the adaptive delegation and the LiTL MCS lock" width="100%"></p>

Timed on focs (24 Nov 2026, reserved cores, median of ten), against the
same ClangIR build of LevelDB without delegation, the adaptive build is
0.95–1.00× at one to four threads, the cost of its gate, and 1.47–2.00×
from eight threads on, where it delegates 97–98% of the sections, at
6.79 CPU seconds per million reads against 8.30 at eight threads. The
ClangIR build alone is 1.11× and 1.12× the original at one and two
threads and 1.00–1.07× from four, so against the original, built with
clang, the adaptive build is 1.02–1.08× at one to four threads, where
handing over every section lost half the throughput at one thread and
0.81× at four, and it costs no extra core there; from eight threads on it
is 1.54–2.00× the original, whose threads spend 47–82% of their time in
the kernel waiting for the mutex, and 1.01–1.06× the delegation of every
section. Against the best LiTL
lock, MCS, it is 0.98× at eight threads and 1.11–1.26× from twelve
([`2026-11-24-d4-adapt`](benchmarks/results/2026-11-24-d4-adapt/NOTE.md),
[`2026-11-24-d4-delegate`](benchmarks/results/2026-11-24-d4-delegate/NOTE.md)).
The threshold between the two, an average wait of 750 ns a section, was
set from untimed runs of this program on this host; another mutex or
processor is not measured.

### Progress guarantees on demand

A queue's default implementation stays the fastest one for its
topology. Where a program requires that a push or pop not wait for
another thread, the runtime offers implementations that guarantee it,
each chosen by its own tag: a bounded ring whose single side finishes its
cell before it publishes its index, so the other side never waits for
it (both sides wait-free with one thread each), a wait-free push
for many producers in the style of Jiffy, and bounded rings of indices
that are lock-free (SCQ) or wait-free within a thread bound (wCQ)
([`runtime/README.md`](runtime/README.md),
[`decisions/0004`](decisions/0004-progress-of-wtc-operations.md)). The
shim announces them to the compiler (`wtc_queue_impl_*` markers), and the
compiler chooses one where a path requires its guarantee
([`docs/progress.md`](docs/progress.md), "Choosing for a requirement";
[`decisions/0007`](decisions/0007-progress-as-levels-and-bounds.md)): for a
bounded queue, the settled ring of its topology, then scq, each only where
every operation of the queue on a requiring path then passes the progress
check and, for scq, where the threads proved are within its bound. jiffy
and wcq are never chosen today: every push of an unbounded queue may
allocate, and both take a per-thread record on a thread's first
operation, which the check counts as blocking for every requirement; wcq
is also announced only with a double-width compare-and-swap that ClangIR
cannot yet compile. A program may still state a tag itself. The
guarantee costs only where it is asked for: the rings of indices run at
0.06–0.79× the bounded ring up to four threads a side (untimed). Timed
on focs (26 Nov 2026, reserved cores, median of ten), adding them left
the defaults where they were: 19 of 22 queue cells are within the
spread of main against itself, W1's single-producer ring is 1.08×, and
a thread pool with one worker was 0.97–0.98×
([`2026-11-26-progress-rt`](benchmarks/results/2026-11-26-progress-rt/NOTE.md)).
That cost was the test after every operation for a hazard record
borrowed past the thread's exit; an operation that finds the thread's
own record now skips it, and the pool with one worker is 0.986× (spmc)
and 0.990× (general queue, level within its interval) the runtime before
(timed on focs, 29 Nov 2026, median of twenty). Two gaps remain: the
spmc pool stays 0.985–0.99× in every code layout tried, and the
single-consumer list with one producer and one consumer (W9 1:1) is
0.983× main; a gain of 1.08× in W10's general queue is code layout, not
the change
([`2026-11-29-hazard-own`](benchmarks/results/2026-11-29-hazard-own/NOTE.md),
[`2026-11-29-hazard-own-layout`](benchmarks/results/2026-11-29-hazard-own-layout/NOTE.md)).

### Cost and safety

| | |
|:--|:--|
| Compile time | 2.9× the same clang on W3 and 2.2× on W7 (26 Dec 2026, five builds each on a busy machine, so rough); it was 1.65× on 21 October, and what grew is `wtc-opt`, from 1.0 s to 3.2–4.5 s |
| Code size | `.text` 2.1% larger than the general build on W3 and 1.0% on W7 (26 Dec 2026) |
| Tests | 876 lit tests (26 Dec 2026), passing at every commit, among them the lifting's findings of 1 Nov 2026, each closed ([`docs/lifting.md`](docs/lifting.md)); the runtime's own tests in CI, plain, under ThreadSanitizer and with the contract checks |
| Races | ThreadSanitizer on the compiler's own output, every positive test, the W3 and W7 builds, and on the current runtime dedup, ferret and spdlog, 30 runs of each configuration ([`2026-10-28-tsan-apps`](benchmarks/results/2026-10-28-tsan-apps/NOTE.md)): no report from a substituted queue (inline rings, the single-consumer queue with up to eight producers, the lock-free queue for one producer with up to four consumers), every output the original's; ferret's one report is PARSEC's own race on a progress counter, which its own build shows too; the ports of ThreadPool and BS::thread_pool, 30 runs of each of 16 configurations on spsc, the lock-free queue for one producer, the single-consumer queue and the general queue, no report and every check passed ([`2026-10-28-pool-libs`](benchmarks/results/2026-10-28-pool-libs/NOTE.md)); planted races are reported |
| Output | ferret and dedup as PARSEC's own build computes them, at 1, 2 and 4 threads a stage |
| Contracts | seven planted violations, each caught: a second producer on the spsc ring and on the spmc queue, a second consumer on the single-consumer queue (each under `WTC_CHECK` and ThreadSanitizer), spsc forced on a queue with two producers and two consumers, and a plain race |
| Declared topologies | wrong declarations made on purpose, per audited ring, not per real bug ([`2026-10-26-declared-recall`](benchmarks/results/2026-10-26-declared-recall/NOTE.md)): of 22 in DPDK's examples and supercollider, 6 stop the build and 13 change the check's verdict (the 6 errors, and 7 verified becoming not verifiable); none is verified; of 18 programs misusing `rigtorp::SPSCQueue`, `moodycamel::ReaderWriterQueue` and `boost::lockfree::spsc_queue` from a second thread, all 18 stop the build, where ThreadSanitizer reports 14 to 17 depending on the run (17 without the libraries' assertions); of the three wrong declarations DPDK has fixed in its history, the two mempools are modelled since 28 October and neither is caught, before or after the fix, because the threads that break them are in another process or in other files ([`2026-10-28-mempool-history`](benchmarks/results/2026-10-28-mempool-history/NOTE.md)); the third is a driver's ring |
| Progress check | whether the check reads the facts that chose the implementation ([`2026-10-28-two-uses`](benchmarks/results/2026-10-28-two-uses/NOTE.md)): of 58 functions marked `WTC_LOCK_FREE`, 3 have a different verdict in the specialised build and the general one, all in examples written to show it; none of 10 in DPDK, Cinder and spdlog |

## What is there

<details>
<summary>The pieces and their state</summary>

| Piece | State |
| --- | --- |
| `wtc` dialect: `mutex` and `queue<T>` types, eleven operations (lock and unlock, push and pop, three batch operations each for the mutex and for pushes, and a critical section run on its mutex's delegation server), topology and implementation attributes; a pop may wait for an element (`pop_wait`, `pop_wait_for`, until the queue is closed), which blocks on every implementation | each operation is verified against the call it lowers to, carries the contract of `decisions/0003`, and answers what it guarantees about progress under its implementation (`decisions/0004`); no memory-ordering attribute yet |
| Lifting CIR calls into the dialect | reads operands through the calling convention, including calls with a hidden return slot; driven from C++ source by the tests |
| Lifting the program's own locked queues | a class that wraps a `std::queue`, `std::deque` or `std::list` under a `std::mutex`, with condition variables, is recognised from its member functions and replaced by `wtc::lifted<C>` over `wtc::queue`, so that the analyses and the specialisation apply to code never ported to the shim; the legality proof is conservative and names the reason for every refusal ([`docs/lifting.md`](docs/lifting.md)). A class whose container is a bounded ring of its own, read from the ring's member functions, becomes a queue with the ring's exact capacity and its answers to a full queue (wait, decline, overrun the oldest), and an overrun that cannot run, by the values the overflow policy can take, is left out of the topology. Of six real queue classes modelled in the tests, spdlog's and CTPL's lift (g3log's is refused since 30 Nov 2026, a precision loss of the points-to analysis in `std::function`'s storage); of the real programs, read from their own sources, CTPL's `bench.cpp` and ferret lift since 30 Nov 2026, when the closed world moved to a directional, field-sensitive, inclusion-based points-to analysis, and spdlog's and g3log's are refused for the causes their remarks name ([`2026-11-30-lift-coverage-pointsto`](benchmarks/results/2026-11-30-lift-coverage-pointsto/NOTE.md)); BS::thread_pool, Bitcoin's CCheckQueue and cpp-httplib's ThreadPool are refused, each for state its mutex guards besides the queue, a count or a time-out. A C struct that keeps a ring of pointers under a pthread mutex is read by evaluating its functions symbolically, the program's own ring helpers included, and becomes the runtime of `shim/c_queue.h`: the ring's exact capacity, the counted close (finished once as many producers as its initialisation names have terminated) and batches moved at one step, a batch's size and its place in the queue decided by one compare-and-swap, so that several consumers' batches are disjoint adjacent runs, as under the mutex. PARSEC's ferret lifts from its unedited sources (`wtc-cc` with several source files, each compiled apart and linked as CIR modules); dedup's queue is refused for its assertions, checks the substitute does not make. The lifted real programs got their hand ports' verdicts on 30 Oct 2026, and ferret's still does: each of ferret's five queues is chosen when built, from the stage's thread count, read through PARSEC's own thread pool, through ferret's recursive loader and one call from the loop (`docs/lifting.md`, "Reading the threads of real programs"), and spdlog's model's from the pool's; on 30 Oct the real CTPL's, with one submitter, was proved spmc, and from 31 Oct to 23 Nov the real spdlog's queue lifted as the general-purpose one, its overflow policy read through `std::make_shared`'s control block, which the analysis does not follow; g3log's was many to many, since one queue class serves one `Active` object per sink. Off by default: `wtc-cc --lift` asks for it. Soundy under the assumptions in [`docs/lifting.md`](docs/lifting.md) ("Assumptions"): an escape analysis (an inclusion-based points-to analysis since 30 Nov 2026) that follows the object's address through casts, integers, memory, calls and pointers to functions, on every build, with deny-by-default models of library functions, decides that code the compiler does not see cannot reach the queue and that the program does not read it as another type, but loses pointers kept in storage built with placement new ([`docs/audit.md`](docs/audit.md), "Defects of the lifting"); it replaced a type-based rule in which reviews kept finding holes |
| Lifting a program's own wait | a class whose `std::mutex` and `std::condition_variable` serve one wait with a predicate that pops a queue atomic on its own and reads atomic flags (CTPL's pool) has the wait replaced by the runtime's eventcount: the waiter leaves the mutex, a notification is a futex wake only for a sleeper, and the spin-or-park policy follows the threads at the wait's two ends and the affinity mask; every condition the proof relies on refuses with a remark ([`docs/lifting.md`](docs/lifting.md), "Lifting a wait"); timed on CTPL, 1.28–1.51× the original with one submitter, 1.02–1.66× with four, and, where the threads outnumber the processors, 1.18–1.72× once that case parks after the pause instead of yielding for a 16 ms budget that did not hold ([`2026-11-24-d5-wait`](benchmarks/results/2026-11-24-d5-wait/NOTE.md), [`2026-11-24-d5-wait-releg`](benchmarks/results/2026-11-24-d5-wait-releg/NOTE.md)) |
| Queue ownership analysis | thread instances by call string; a spawn in a loop is many threads, and a counted loop's are recorded as one per iteration, `main` is a thread, parameters resolve by index; a queue pointer loaded from a field, or from a slot or global written more than once, is resolved from every write of it, and an operation that may act on one of several queues counts on each; a queue may be a global, a local, a member of a struct or a heap object, whose verdict is kept on the one constructor call that builds it, or a member of an object the walk cannot place, identified by its record type and offset as that member of every object the one constructor call builds; a thread started with `std::thread` runs the function the constructor was handed, a lambda, a function or a member function, found through the state object the constructor builds, and a thread started below a counted loop through calls that each start exactly one (a vector's `emplace_back`) is one per iteration; an array of queues is one queue, every element together; a record built field by field and copied whole (a compound literal) keeps its fields' values; threads started on the two arms of one branch, never both alive, count as one, unless the function or one of its callers can return twice (`setjmp` and its kind) or jumps with `goto`; whatever it cannot resolve is `unknown`, and so is a queue whose address an operation it does not recognise may let out ([`docs/audit.md`](docs/audit.md)). A topology the program declares is checked: certainly broken fails the build, naming the threads. Declarations are read from the shim's tag, from a DPDK ring's flags and its `sp`/`sc` calls, from a DPDK mempool's flags or ops (an mbuf's free counted on its pool when its allocation is in sight, and on every pool that may hold mbufs when not), and from the type of four libraries' single-producer single-consumer queues |
| Borrow analysis | proves, for each pop of an spsc queue, that the program neither copies the returned `shared_ptr` nor keeps it or a pointer into the element past the local variable it is returned into |
| Specialisation | rewrites the topology tag of every queue proved SPSC (to the form whose pop uses the consumer's frame when its consumer borrows and the element type allows it), of every queue proved to have one consumer and many producers to the segmented queue's single-consumer form, and of every queue proved to have one producer and many consumers to the queue whose consumers claim cells with a compare-and-swap; where a side's threads are all started by one counted loop whose bound is settled before the queue is built, the tag is chosen when the queue is built, from whether that loop will run at most once (`decisions/0005`); anything unclear keeps the general-purpose implementation |
| Batching | in a function marked `WTC_BATCH`, a loop of pushes in which nothing can wait for an unpublished element becomes one batched run, and a loop that takes and lets go of one mutex on every iteration, with nothing in it that can wait for another thread, holds the mutex across its sections, letting it go every 64, where the work between sections is estimated under the crossover measured for the class of host and the number of threads that take the mutex (`decisions/0006`) |
| Delegation | the critical sections of one mutex the build names (`wtc-cc --delegate Class::member`), read from any lock of it to its unlock on every path, through `std::lock_guard`, `std::unique_lock`, pthread calls and the program's own wrappers and lock objects (read from their bodies), in a function made a flat graph of blocks, are outlined, their own lock and unlock included, and run by a server thread for that mutex over the single-consumer queue (`runtime/delegate.hpp`), one server per mutex so that waiting for it is waiting for the mutex; with every operation of ClangIR it does not know refused, each section is delegated only where the pass finds that it cannot tell which thread runs it, waits for no other thread but by locks it lets go, takes no recursive mutex and lets no exception out, and every refusal names its reason ([`docs/delegation.md`](docs/delegation.md)). LevelDB, library and `db_bench` built through ClangIR as one program: `DBImpl::Get`'s two sections and `GetSnapshot`'s are delegated, thirty-three others refused, and ThreadSanitizer reports nothing. The build names the mutex; the runtime delegates a section only while the mutex is contended, from a moving average of what a section waits for it, and runs it on its own thread while it is free or lightly contended, so an uncontended mutex never starts a server and a cooled one gives its server up (`WTC_DELEGATE_MODE=always` delegates every section). Timed (24 Nov 2026, readrandom), against the same ClangIR build without delegation: 0.95-1.00x at one to four threads and 1.47-2.00x from eight threads on, at 6.79 against 8.30 CPU seconds per million reads at eight; against the original, built with clang, 1.02-1.08x and 1.54-2.00x (ClangIR alone is 1.11-1.12x the original at one and two threads); from eight threads on 1.01-1.06x the delegation of every section and 0.98-1.26x the best LiTL lock |
| Progress check | a function marked `WTC_LOCK_FREE` that can reach a blocking operation fails the build with the call chain |
| Lowering back to CIR | faithful, restores the original argument attributes, and leaves no attribute of ours behind |
| Specialised implementations | `runtime/spsc_ring.hpp`, an unbounded wait-free ring holding elements in raw storage, popped by moving, published per element or per run; `runtime/segment_queue.hpp`, the general-purpose queue, linearisable, its cells taken with one fetch-and-add and its segments freed through hazard pointers (`runtime/hazard.hpp`), and in its single-consumer form the queue for many producers and one consumer; `runtime/spmc_queue.hpp`, the queue for one producer and many consumers, segments the producer fills and publishes alone and whose cells the consumers claim with a compare-and-swap, lock-free; `runtime/waiter.hpp`, how a waiting pop waits on any of them, chosen when the queue is built (spin, sleep in the kernel, or spin for a few microseconds and then sleep), an eventcount whose publish wakes a consumer only when one is asleep; `runtime/bounded_ring.hpp`, a bounded queue whose capacity is exact, its fullness decided by ticket counters rather than by its cells, for the bounded queues programs write themselves; `runtime/index_ring.hpp`, bounded queues over rings of indices for a path whose push or pop must not wait for another thread, lock-free (the SCQ ring) and wait-free (the wCQ ring, given a double-width compare-and-swap that is one instruction and at most the threads it is built for alive at once); all tested plain, under ThreadSanitizer and with their contract checks, in CI |
| Measurements | the harness, eleven workloads (W10 is the ablation: the runtime's queues used directly, synchronisation strength and element ownership alone and together; W11 a thread pool; W12 a pipeline against the same stages fused) and the baselines above in `benchmarks/`; the evaluation's timed legs in `benchmarks/scripts/campaign.sh`, their results, summaries and notes under `benchmarks/results/`, and the PARSEC ports, ferret and dedup, in `benchmarks/apps/` |
| False-sharing diagnosis | the same thread walk over field accesses; `definite`, `possible` and `cold` verdicts, each a claim with a test; arrays and heap objects are counted as unidentified, not guessed at |
| Alignment by owner | raises a global a different thread repeatedly touches to a line of its own; kept as a measurement, since on memcached it is close to a build flag |

The second direction, memory layout by owner, has its analysis and its
first result: the same thread walk over field accesses reports pairs of
fields that different threads repeatedly touch in one cache line, and
[`docs/corpus.md`](docs/corpus.md) says how it was tested, with a census of
what seventeen codebases pad by hand.

The analysis sees one module: a translation unit, or several source
files that `wtc-cc` compiles apart and links into one CIR module with
`wtc-link` (in main since 23 Nov 2026, PR #67). A queue handed to code it cannot
see, or that files of the program it was not given may name, keeps the
general-purpose implementation. A module with `main`, linked with no library
but those of C, C++ and the compiler, is taken for the whole program: that
takes for granted that these libraries load no code that touches a queue. A
program that loads plugins, with `dlopen` or through any other library, is
not taken for whole (`docs/audit.md`). An array of queues gets one
verdict for all its elements, which is exact only when every element has
the same threads, and a queue whose constructor call also builds another
queue (a struct's constructor run for two objects) keeps the
general-purpose implementation: the safe direction, but not the useful
one. Specialisation is chosen from what is legal, not from what pays. Of
the two measured crossovers, coarsening's (about 100–500 ns between
sections on one host, 50–180 on another) has a cost model, whose
thresholds belong to the host it was measured on; fusion's (about 18 ns a
stage) has a cost condition written down and no pass. Delegation decides
as the program runs, from the measured wait for the mutex (above).
[`docs/audit.md`](docs/audit.md) records what is closed and what is not.

</details>

## Building

WTC is an out-of-tree MLIR project. It needs a Clang built with ClangIR
enabled, which is off by default, so a distribution package will not do. It
relies on `cir::AnnotationAttr` and the `annotations` field of `cir.func`, both
of which are in upstream llvm-project.

The exact revision is pinned as the `llvm/` submodule. Do not use a different
one and expect it to work. The submodule points at `focs-lab/llvm-project-wtc`,
a fork of upstream, on its `wtc/main` branch. That branch carries none of our
own commits yet; it exists so that when it does, everyone can get them. See
`decisions/0001-out-of-tree-with-a-pinned-llvm.md`.

```sh
git clone --recurse-submodules https://github.com/focs-lab/wtc
cd wtc
```

The quickest way in is the prebuilt toolchain image, which is what CI uses. It
is a private package, because this organization does not allow public ones, so
sign in to the registry once. Any token with `read:packages` will do:

```sh
gh auth refresh -h github.com -s read:packages
gh auth token | docker login ghcr.io -u "$(gh api user -q .login)" --password-stdin
```

Then:

```sh
# <pin> is the first twelve characters of the pinned llvm revision:
#   git rev-parse HEAD:llvm
docker run --rm -it -v "$PWD:/src" -w /src \
  ghcr.io/focs-lab/wtc-toolchain:llvm-<pin>

cmake -G Ninja -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DMLIR_DIR=/opt/llvm/lib/cmake/mlir \
  -DLLVM_DIR=/opt/llvm/lib/cmake/llvm \
  -DClang_DIR=/opt/llvm/lib/cmake/clang \
  -DLLVM_EXTERNAL_LIT="$(command -v lit)"
cmake --build build
cmake --build build --target check-wtc
```

On Apple Silicon add `--platform linux/amd64`; the image is x86-64 only. If the
pull is denied, you are either not signed in or not a member of the
organization; `docs/toolchain.md` covers both.

To build the toolchain yourself instead, follow `docs/toolchain.md`. It carries
the exact flags, the measured time, memory and disk it took, and the one
default that has to be overridden or the test suite cannot run at all.

Two things to know either way. Build the toolchain outside `llvm/`, or the
submodule shows up permanently dirty, because the superproject's ignore rules
do not reach inside it. And pick the job count from the machine's memory rather
than its core count.

## Layout

```
llvm/         llvm-project, pinned; a submodule on our fork's wtc/main
mlir/         the dialect, the passes and wtc-opt
shim/         the wtc:: headers a user program includes
runtime/      specialised implementations the compiler substitutes in
benchmarks/   workloads, baselines and measured results
examples/     small programs the tests compile through the whole pipeline
test/         lit tests, including .cpp tests that start from source
decisions/    why the project is built the way it is
docs/         motivation, glossary, audit, related work; figures/ for this page
docker/       the toolchain image CI and contributors build against
tools/        wtc-cc (the whole pipeline), the verdict sweep, publishing,
              branch policy
.github/      the workflow and the review rules
```

## Contributing

Everything lands through a pull request. `main` takes no direct pushes. Every
change that alters behaviour brings a test; a bug fix brings the test that
would have failed before it. File moves and renames go in their own commit,
never mixed with substantive changes.

`CODEOWNERS` assigns reviewers by directory, on purpose: whoever does not own a
part reviews it.

To change LLVM itself, commit inside `llvm/` on `wtc/main` and push it, then
record the new commit in a pull request here that changes nothing else. The pin
moves on its own, never as a side effect.

## License

Apache License 2.0 with LLVM Exceptions, the same terms as llvm-project, so
that anything worth sending upstream can go upstream without relicensing.
The directories under `benchmarks/apps/` differ: each is under the licence
of the program it ports, in its `LICENSE`. `ferret`, from PARSEC's Ferret
Toolkit, is under the GNU GPL, version 2 or later; `dedup`, from PARSEC,
under BSD-3-Clause; `spdlog` and `bs-thread-pool` under MIT; `threadpool`
under zlib; `ctpl` under Apache 2.0; `g3log` is in the public domain
(Unlicense). The queues vendored under `benchmarks/third_party/` keep their
own (`VENDORED.md` there).
