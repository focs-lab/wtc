# runtime

Specialised implementations the compiler substitutes for the general-purpose
ones in `shim/`. Each one is written and measured here *before* any pass
learns to emit it. That order matters: it establishes the ceiling. If a
hand-written single-producer, single-consumer ring is not meaningfully faster
than the general-purpose queue on a real workload, no amount of compiler work
will make it so, and it is better to find that out in week two.

Every implementation carries, in its header comment:

- the fact the compiler must prove before substituting it;
- what breaks if that fact is false;
- the measured numbers against the general-purpose baseline, and on what.

## What is here

| file | substitutes for | the fact to prove |
|---|---|---|
| `spsc_ring.hpp` | `wtc::queue<T>` | exactly one thread ever pushes, exactly one ever pops, the copy or move a push runs does not push to the same queue, and the destructor runs after both are done (the consumer may still read an element it was lent) |
| `readers.hpp` | nothing: where a queue is destroyed while another thread reads the element it was lent, keeps the block with it until that thread ends | the reader uses the element only in the frame that popped it, and that frame stays on its thread |
| `segment_queue.hpp` | nothing: it is `wtc::queue<T>`'s general-purpose implementation | none: any number of producers and consumers |
| `segment_queue.hpp`, single-consumer form | `wtc::queue<T>` | exactly one thread ever pops, any number push, and the destructor runs after all are done |
| `spmc_queue.hpp` | `wtc::queue<T>` | exactly one thread ever pushes, any number pop, the copy or move a push runs does not push to the same queue, and the destructor runs after all are done |
| `stream_gate.hpp` | nothing: whether a single consumer waits for a batch, shared by the ring and the single-consumer form | none |
| `element.hpp` | nothing: an element moved where an exception has nowhere to go ends the program, written out because ClangIR loses some `noexcept`s | none |
| `mutex_order.hpp` | nothing: the barriers around the operations of a queue that takes the place of one under a mutex (`shim/lifted.hpp`, `shim/c_queue.cpp`), which keep the order the mutex gave them in the whole program | none |
| `own_push.hpp` | nothing: with `WTC_CHECK`, catches an element whose copy or move pushes to the one-producer queue it is entering | none |
| `hazard.hpp` | nothing: hazard pointers for the segmented queues, one slot for pops, one for a push and one for each of up to four pushes nested in it through elements' code (a fifth aborts), one for a push whose elements run no code, and the records by which the wait-free ring's thread slots tell a live thread from one that has exited; a thread's first operation takes a record without allocating unless more than 256 are held at once or the pthread key that gives it back at exit is not among glibc's first 32, and a fork's child gets back the records of the threads that did not survive (not after `_Fork()` or a raw clone, which run no atfork handler); a program and its shared objects share the one domain where the dynamic linker can bind them to one copy of its symbols (the header lists where it cannot; `WTC_CHECK` catches a queue passed there) | none |
| `waiter.hpp` | nothing: how a pop that waits for an element waits (spin, park, or spin then park), and the wake-up a publish owes a sleeping consumer, shared by every queue above; also a wait whose loop is the caller's (`begin`, `step`, `end`), for a program's own wait lifted off its condition variable (`shim/lifted.hpp`) | none |
| `bounded_ring.hpp` | a bounded ring a program wrote itself under a mutex (spdlog's `circular_q`), through `shim/bounded.hpp` | the ring's capacity and its answers to a full queue, read from its member functions (`docs/lifting.md`, "The bound"); with one producer or one consumer, that side is single |
| `bounded_ring.hpp`, through `shim/c_queue.cpp` | a ring of pointers a C program wrote itself under a pthread mutex, with an end count (PARSEC ferret's and dedup's `queue.c`) | the ring's capacity, read from its initialisation; with one producer or one consumer, that side is single; batches with any number of producers and consumers (`docs/lifting.md`, "C queues") |
| `index_ring.hpp` | nothing yet: a bounded queue no operation of which waits for another thread, lock-free (SCQ ring) or wait-free (wCQ ring), for a path that requires it (`decisions/0004`) | at most the `threads` it was built for: operations in flight at once, an operation that an element's constructor, move or destructor starts on the same queue counting apart (and for the wait-free ring also threads alive at once that have operated on it, since each holds one of the ring's thread slots until it exits); the capacity semantics of the variant chosen (plain or exact, below) |
| `delegate.hpp`, through `shim/delegate.cpp` | a critical section of one mutex, run under it by the thread that reaches it while the mutex is free or lightly contended, and by a server thread for the mutex while it is contended (`--wtc-delegate-sections`) | the section does not depend on the thread that runs it, waits for no thread but by locks it lets go again, takes no recursive mutex and lets no exception out (`docs/delegation.md`) |

`spsc_ring<Slot, kSlots>` is an unbounded wait-free ring of blocks of 128 KiB
each. It keeps the generic queue's contract: FIFO, `push` never
blocks or fails, `try_pop` never blocks and says empty only when the queue
was empty. It orders nothing against other objects, as no queue here does,
and unlike the generic queue's, on x86-64, its push is no full barrier
(`decisions/0003`). The consumer keeps its distance from a streaming producer: when it
catches up and finds fewer than a batch of elements published it waits,
boundedly (about 64 pauses), for the batch, but only while
`stream_gate.hpp` reads the producer as streaming (an element faster than a
line crosses between cores; a paced producer is not waited for, apart from
a rare bounded probe that keeps the gate from locking shut), so that a slot line crosses the cores
once rather than once per element in it; the batch tracks the producer's
rate, one for a trickle and up to thirty-two lines' worth for a stream,
and the wait polls the producer's counter about as often as the batch
should take to fill, from an estimate of that rate, since every poll takes
the counter's line from the producer. The shim instantiates it, like every
other implementation, with `Slot = T`: the element lives in its slot, a
push copies or moves it there, and the consumer takes it by moving it out
(`try_pop(T&)`), by lending it in place (`spsc_inline`), or as the
`shared_ptr` the original API returns, which the consumer allocates from
the slot, so that no allocation ever crosses the threads.

A lent element is still the reader's own when another thread destroys the queue
(`readers.hpp`). Each pop that lends notes the thread that made it. The
destructor frees every block but the one with the lent element, and that one too
if the reader is the destroying thread or has ended; else it links the block to
the reader's place in a table of 256, and the thread's pthread-key destructor
frees it. A place is taken by a thread's first such pop, with no lock and no
allocation. A thread that finds none, whose keys are destroyed already, or that
could set the key only by allocating (glibc, from the 33rd key of the process
on), counts as one that never ends, and so does main in effect: what is kept for
it stays, reachable, to the end. The blocks kept are counted; from 8 MiB on, 64
of the default size, a queue built as `spsc_inline` runs as `spsc`. The queues
built before may each add a block to that, of the two and more they had.

`segment_queue<Slot, kManyConsumers>` is an unbounded linearisable queue over
a list of array segments ("FAAArrayQueue"): a push takes the tail segment's
next cell with one fetch-and-add and fills it, a pop takes the head
segment's next cell the same way, and a drained segment is freed through
the hazard pointers of `hazard.hpp`. A batch takes its cells with one
fetch-and-add. With many consumers a pop that reaches a cell no push has
reserved yet skips it after a short wait, and one that reaches a reserved
cell waits for it to be filled, so that a batch is never torn; the
single-consumer form never skips and takes no read-modify-write on its
side, and at a reserved cell takes the earliest full cell past it, so that
it never answers empty while a finished push's element is in the queue; it
does not wait, and costs O(h²) in the h cells it has passed and not taken
(filled or not: a batch still being filled leaves up to its length of
them), allocating past 64 of them, plus at most one segment retired: when
the earliest of those cells is taken the head moves past every cell taken
meanwhile at once, so no pop pays for the history behind a stalled push.
Its pushes take their cells from the segment's own counter and retry in
the next segment when other pushes filled the one they took a cell in, so
a push is lock-free. Built with `kOneCounter` (the shim's `jiffy` tag),
its pushes take their indices from one counter for the whole queue, as
Jiffy's do, and then find the segment that holds the index, so a push is
wait-free; that form costs throughput with several producers (the
consumer meets taken and unfilled cells more often), so it is what a
program gets only where a path requires a wait-free push. Each time it protects the tail it reads
it at most five times (a first read and four reloads), since a hazard
pointer's read retries for as long as other pushes keep moving the tail,
and otherwise marks every segment of its own queue to be kept
(`hazard::protect_all`, one store and one more read) until it has found
the segment of its index. The mark carries the queue's count of retired
segments when it was published, so it keeps only what the consumer
retires after that, and other queues are not affected; the consumer
cannot pass the push's unfilled cell meanwhile, so one push keeps back at
most the segments below that cell, the queue's backlog when it took its
index, overlapping pushes those retired since the oldest one's mark; a
push preempted while it holds the mark keeps them that long. The push
lets go before it constructs its
elements, so no program code runs while it holds the mark.
A producer that stops for ever between
reserving and filling a cell keeps the consumer's head there. In the
one-counter form the segments after it whose every cell the consumer has
taken are folded, as Jiffy folds its buffers: their states and cells are
freed, and only a small record per segment stays until the head passes
them. The default form keeps them whole, since reaching the cells
through a separate body cost it a tenth of its throughput.

`waiter` is what a waiting pop (`pop_wait`, `pop_wait_for` in the shim)
adds to a queue, the same for every implementation and without changing
any of them: it needs the queue's non-blocking pop and a call after every
publish. It is an eventcount. A consumer about to sleep counts itself
among the waiters, reads the futex word, looks at the queue once more, and
sleeps only if that look found nothing and only while the word is
unchanged; a publish reads the count of waiters and wakes one only if
someone is there. A sequentially consistent fence on each side, after the
consumer's count and after the producer's publish, is what keeps a
publish from slipping past a consumer that is going to sleep (the comment
at the top of the header gives the argument). The wait policy is chosen
when the queue is built: `spin` polls with a pause and then yields and
never sleeps, so a push owes it no wake-up and pays only a read of the
policy and a branch; `park` sleeps in
the kernel after one more look; `spin_then_park` polls for a budget of
`WTC_SPIN_NS` nanoseconds (4 µs, about what a sleep and its wake-up cost
together), converted to the processor's ticks at the rate
`stream_gate.hpp` measures, then sleeps. A queue whose policy can park
pays one fence and one load per publish, and the futex wake only when a
consumer sleeps. The fence makes the producer wait for the line its
publish wrote, which a polling consumer keeps taking, so on a queue that
streams it costs more than the rest of the push; the shim's default is
therefore `spin`. `close()` wakes every sleeper, and from then on a
waiting pop that finds the queue empty returns false; elements pushed
before it are still popped.

`bounded_ring<T>` is a bounded linearisable FIFO queue whose capacity is
exact. Pushes and pops take tickets from two counters, and ticket i is
cell i mod R, R a power of two at or above the capacity, each cell with a
sequence number as in Vyukov's bounded queue; but fullness and emptiness
are decided by the counters (tail - head against the capacity, the second
counter read after the first), not by the cells, so a pop stalled between
its ticket and its cell does not make the queue look full, and every
answer is the one a sequential bounded queue gives at the operation's
compare-and-swap. A push that overruns takes the oldest element's ticket
and its own in one compare-and-swap of head and tail packed into one
word. A ring built for batches keeps them in that word too: a run of
pushes or of pops (`try_push_n`, `consume_n`) decides its size k, the
least of what it asks for and the room or the elements there are, and
takes its k tickets in one compare-and-swap of the word, so a batch is
adjacent in the queue and sized as one appended or taken under a mutex
is, whatever the other threads on either side do. With two words a batch
would be sized by the other counter as read before its step, and a
batched pop and a batched push crossing there would each see the queue
before the other: two elements queued, capacity four, both asking for
ten, the pop takes two and the push appends two, where the mutex gives
two and four or four and two. Every operation of the ring takes its
ticket and then fills or empties its cell, so a pop may wait for the push
of its ticket and a push for the previous lap's pop: blocking, on every
topology. Built settled (the shim's `spsc_settled`, `mpsc_settled` and
`spmc_settled` tags), a single side orders its steps as the classic
two-index ring does: one producer fills its cell before it publishes
tail, one consumer moves its element out before it publishes head. Then
no pop waits for a push with one producer and no push waits for a pop
with one consumer, so both sides of the spsc form are wait-free, an mpsc
push and an spmc pop lock-free; the many side's wait for the other
remains. The order costs throughput (the other side no longer overlaps
the fill), so it is what a program gets only where a path requires it.
The shim's `wtc::bounded<T>` puts two waiters on it, one per side: a pop
waits while it is empty, a push while it is full, and each publish wakes
the other side's sleeper, with the same fences as the pop's waiter;
`close()` closes both.

`index_queue<T>` is a bounded queue over two rings of indices, the SCQ
ring of "A scalable, portable, and memory-efficient lock-free FIFO queue"
(DISC 2019) used with that paper's indirection: a push takes a free cell's
index from one ring, constructs its element there and enqueues the index
in the other; a pop dequeues an index, moves the element out and gives
the index back. No operation waits for another thread: a producer stopped
anywhere inside its push holds one cell and stops nobody, and the
consumers take the other producers' elements past it, which is what the
bounded ring cannot do with many producers; nothing allocates after
construction. Every operation is lock-free. The price is two ring
operations per queue operation and the capacity: the plain variant
refuses a push when no cell is free, so pops and pushes in flight count
against it; the exact variant keeps a count that a pop gives back as
soon as it has its index, and has spare cells for the pops still moving
out, so a pop held in its move does not make the queue look full, but a
push in flight still counts for the pushes after it and not for the pops,
and so does a pop between taking its element and giving its place back
(on the wait-free ring that can be long: from a helper's finishing its
request to its own return from the ring): its pops and accepted pushes
are linearisable, and a refusal is justified by elements queued and
places those operations hold together, which is not linearisable as a
bounded queue (`index_queue_test inflight` shows the history for a push;
the header says why a queue whose pushes build their elements cannot do
better without helping). Its tests are `index_queue_test`
(answers against a sequential queue, three-thread histories searched for
a linearisation, a pop held in its move, the exact variant's spare cells
all in use, frozen producers and consumers, the ring churned and drained,
stress) and the GenMC configurations in `test/model/`, with deliberate
bugs that each must catch.

The same queue over `wcq_ring`, the wait-free ring of "wCQ: a fast
wait-free queue with bounded memory usage" (SPAA 2022), makes every
operation wait-free, under two conditions: the double-width
compare-and-swap is one instruction (`-mcx16` on x86-64, LSE on AArch64,
checked at build and at run time), and every thread operating on the
ring holds one of its `threads` thread slots, which holds while at most
`threads` threads that have operated on it are alive at once. After 16
tries (64 for a dequeue) an operation publishes a request in its slot's
state and every other thread, once every 16 operations, helps one
pending request, through a counter that the helpee and its helpers move
once per attempt and entries updated with that compare-and-swap. A
thread takes a slot at its first operation on the ring, the first free
one in index order, and holds it until it exits; a slot whose holder has
exited, or did not survive a fork, is free again (the header proves that
a thread never finds every slot held while the condition holds). A
thread past the bound runs SCQ's loops, lock-free and counted by
`fallbacks()`, and while one does the others are not wait-free either;
with `WTC_CHECK` the ring aborts instead. A thread whose hazard record
could not be tied to its exit (`hazard.hpp`: the key's allocation
failed) takes no slot, since its exit would not free it, and runs the
same counted fallback until it is tied; so does an operation from a key
destructor that runs after the thread's exit has given its record back,
which borrows a record for its own length. The paper proves the steps
finite and gives no closed form; none is claimed. Measured instead
(`wcq_test frozen`, seven threads on a queue of four, one more thread
frozen in turn at every point of its own operation): the most steps an
operation of the others took varies from run to run; over six runs on
a-p13 on 24 and 25 Nov 2026, with the ring's own thread slots, it was 25
to 150 with the defaults, and over seven, 515 to 540 in a build where
every enqueue takes the slow path and every operation helps. Porting it
found several places where the paper's figures, the published code or
both lose or double an element on the slow path, all fixed and listed in
the header; the ring churn of `wcq_test ring` and the stress and
linearisability rounds of `index_queue_wcq_slow_test` are what found
them.

Neither ring is fast. Untimed on one machine, against the bounded ring
with any number of producers and consumers, the queue over the SCQ ring
ran at 0.24 to 0.78 of its throughput and the queue over the wCQ ring at
0.06 to 0.79, from one to four threads on each side (at one producer and
eight consumers the wCQ queue moved 0.1 million elements a second), and
at about the ring's with eight on each side. So they are what the
compiler picks only for a path whose progress requirement the bounded
ring cannot meet (the shim's `scq` and `wcq` tags), never by default.

What is model-checked and what is only tested. GenMC (`test/model/run.sh`,
RC11, every execution of a few operations explored to completion, loops
unrolled to a bound) checks the SCQ ring and the queue over it on rings
of two and four indices. Of the wCQ ring it checks, on a ring of two
indices with no patience and help on every operation, and on 32-bit
halves rather than 64-bit pairs, only two configurations to completion:
an enqueue that a dequeue must then see (`wcq_empty`), and two enqueues
on the slow path, each helping the other's request (the helpee taken in
turn, FIN, the production at a round's position, and the drain's
finalising of an entry produced with Enq clear: `wcq_enq2`, 16316
executions). The configurations with a dequeue on the slow path or with
more operations (`wcq_enqdeq`, `wcq_fifo`, `wcq_pair`, `wcq_wrap`) do not
complete in the 15 to 30 minutes tried and check only what they explored;
`wcq_enqdeq` finds the deliberate bug its run.sh entry names within its
first 38 executions. Of the rest it checks, each to completion in at most
a few minutes and on the headers themselves (their waits cut to one pause),
the segment queues in their three forms and the spmc queue on segments of
two cells with their real hazard pointers, the hazard pointers alone, the
spsc ring on blocks of two, the bounded ring at capacity one and two, and
the eventcount over a modelled futex: two or three threads, one to seven
pushes, and for each a few deliberate bugs that must be found. Everything
else is tested, not model-checked: the slow-path dequeue, the fast path's
interplay with the slow one, rings and queues of realistic size, more
threads than that, the thread slots and their reuse across thread exits and
forks, exceptions, batches on the segment queues, and the single consumer's
waits (`wcq_test`, `index_queue_test`, `hazard_test`, `throw_test`, the
stress tests above, all plain and under ThreadSanitizer).

A queue may be destroyed only after every push to it has returned (its
producers joined, or otherwise ordered before the destructor), not as
soon as its last element has been popped: a push wakes sleepers after its
element is visible, so a consumer can take the element while the push is
still reading and writing the waiter. A one-shot reply queue on the
requester's stack, destroyed when the reply arrives, would let the
replying thread write freed memory. Folly's and moodycamel's queues ask
the same.

Contract checking: build with `-DWTC_CHECK` and every ring records the first
producer and the first consumer thread and aborts the moment a different
thread appears in either role. That turns each static verdict into a claim
the program checks at run time, and it is the negative control in the
benchmark protocol.

## Tests

`test/` is a standalone CMake project with no LLVM dependency. It builds with
the system compiler, which matters because the pinned ClangIR clang has no
sanitizer runtime.

```sh
cmake -S runtime/test -B build-rt -DCMAKE_CXX_COMPILER=clang++-18
cmake --build build-rt && ctest --test-dir build-rt --output-on-failure

# ThreadSanitizer variant; under g++-13 prefix ctest with `setarch x86_64 -R`
cmake -S runtime/test -B build-rt-tsan -DCMAKE_CXX_COMPILER=clang++-18 -DWTC_RT_SANITIZE=thread
# Contract-check variant
cmake -S runtime/test -B build-rt-check -DCMAKE_CXX_COMPILER=clang++-18 -DWTC_CHECK=ON
```

The suite includes tests that must fail: a two-producer run of the ring, a
two-consumer run of the segmented queue's single-consumer form and a
two-producer run of the spmc queue, which TSan has to report and
`WTC_CHECK` has to abort; and a waiter that drops its wake-ups, which the
waiting pop's test has to catch asleep. A suite that cannot fail proves
nothing, which is a lesson this project has already paid for once.

`bounded_test` runs the bounded queue through `wtc::bounded`: every
answer and every size against a sequential ring, on both layouts and
every topology; a pop held between its ticket and its cell while pushes
take the room it made (the exactness of the bound); producers that wait
for room and consumers that wait for elements at capacities one to three,
on every topology and policy; one producer kept against a full queue of
one, so that a pop lands in every phase of its going to sleep; `close()`
with producers asleep on a full queue and consumers on an empty one; and
discards and overruns under contention, where every push must have
arrived, been refused or been overrun, once. Its waiters with the wake-ups
dropped must leave a producer asleep against room, and a second producer
on a queue built for one must be caught by `WTC_CHECK`.

`mutex_order_test` runs two threads against each other on lifted queues,
round after round, each doing one operation and then looking for what the
other did: between two queues, a queue and a flag, and around operations
that both succeed, on every tag, bounded and not, the C queues and a lifted
wait. That neither sees the other must never happen. Built without the
barriers of `mutex_order.hpp`, each kind of case must be caught
(`mutex_order_none_is_caught`; x86-64, not under a sanitizer).

`c_queue_test` runs the runtime of lifted C queues through its C entry
points: every answer of the single and batched forms, the queue's contents
and the caller's ring indices against the original's ring with its end
count, at capacities zero to six; producers pushing single elements and
batches against one consumer popping batches, where every element must
arrive once, in order per producer, and every batch pushed as adjacent
elements; four producers against four consumers popping batches with
random limits and room, where every batch popped must be an adjacent run
of one order of all elements that keeps each producer's order and its
batches adjacent; a batched pop and a batched push crossed between
deciding their sizes and claiming their tickets (a hook compiled into
`c_queue_crossing` only), whose sizes must be an outcome of the
original's mutex; consumers asleep until the last producer terminates. More
terminations than producers must end the program when the queue finishes
at exactly that many (the program tests `==`), and change nothing when it
finishes at at least that many (`>=`); a limit beyond any `int` is no
limit; a batch with nothing to move, woken in place of a push or pop that
has something to move, must pass the wake-up on; and destroy, called by a
consumer as soon as it has seen the queue finished, must wait for the
last termination still inside the runtime (a hook compiled into
`c_queue_destroy` only). A second consumer on a queue built for one must
be caught by `WTC_CHECK`.

`waiter_test` runs the waiting pop through the shim's queue on every
topology and every wait policy: the lost wake-up's window forced (the
consumer held between its last look and its sleep while the producer
publishes, and while it closes the queue); one element at a time, pushed
after a random delay so that it lands in every phase of a consumer going
to sleep, and waited for before the next; producers pausing at random,
pushing one by one and in runs, with every element taken before the queue
is closed; `close()` with consumers asleep, with and without elements
left; and the time limit. A consumer left asleep with an element queued is
reported as a lost wake-up, with a deadline, rather than hanging the run.

The lagging-consumer unit test found a real bug on its first run: the block
the producer starts in never received its `end` mark, read as drained one lap
later, and was reused under the consumer. The two-thread stress test had
passed, because in lockstep the consumer never fell a full lap behind. Keep
both kinds of test.

## Measured numbers

From `benchmarks/results/`, not from memory. Current, through the shim,
one producer and one consumer, 64-byte elements, geometric mean over five
allocators (`2026-10-28-eval-w1`, paired runs on a two-socket AMD host,
frequency not fixed):

| | general-purpose queue | this ring, `spsc` | this ring, `spsc_inline` |
|---|---|---|---|
| throughput | 15 M/s | 105 M/s, about 6.7× | 158 M/s, about 10.2× |

Over sizes and allocators the inline ring is 11× the general-purpose
queue (5.1–27×) and 0.84× rigtorp's ring (behind at 8 bytes, 0.87–1.30×
at 64 and 256). Latency (`2026-10-27-eval-w2`, after the gated wait):
at one element a microsecond the inline ring's p99 is 173 ns against 287
for the general-purpose queue and 180 for rigtorp's ring, and its median
the shortest measured at every rate.

The September gate's numbers (`docs/gate.md`), against the two-lock list
the general-purpose queue then was, are kept as history: 3.07× throughput,
a p99 of 1,716 ns against 10,906 at one microsecond offered, and the
observation that the inline ring ran 148 M/s against 3.6 with the
`shared_ptr` the shim handed back. That ordering of the two costs held for
the old queue; for the current one, whose element already lives in its
cell, removing the shared counters is the larger step (6.6× through the
shim, 8.4× in the ablation) and lending instead of allocating the smaller
(1.7×; see the README's "What each fact buys").
