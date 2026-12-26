# Why substituting a queue preserves the program

A sketch of the correctness argument, in the form a paper's section would
take: what the analyses prove, what each implementation promises under
those facts, and why a program whose queues the compiler has changed does
what the original may do under the queue's contract and nothing else. The contract is
`decisions/0003`; progress is `decisions/0004`; the run-time choice is
`decisions/0005`; the invariants of each implementation are stated at the
top of its header under `runtime/`; the shim that carries the tag is
`shim/queue.hpp`. Nothing below adds a promise those files do not make.

## 1. The objects and their operations

A queue object `q` of type `wtc::queue<T>` is built once, with a tag, and
destroyed once. Between the two, threads call `push` (copy or move an
element in), `try_pop()` (the oldest element, or null, as a `shared_ptr`),
`try_pop(T&)` (the oldest element moved into the caller's object, or
false), the batch operations, which are a `push` run published
together, and the waiting pops, `pop_wait(T&)` and `pop_wait_for`, with
`close()`. The tag selects an implementation when the object is built and
never changes afterwards (`shim/topology.hpp`).

The original program uses the general-purpose implementation for every
object. The substituted program uses, for some objects, one of `spsc`,
`spsc_inline`, `mpsc` or `spmc`, or a tag computed at construction from a
loop bound (`decisions/0005`). Everything else is the same code.

**Definition 1 (observable behaviour).** The sequence of values each
thread obtains from its pops, the answers "empty" it receives, the values
every other operation of the program computes, and the happens-before
relation among the program's own accesses to memory, as the C++ memory
model defines it, restricted to operations other than the queue's internal
ones.

**Definition 2 (the contract).** An implementation is a *contract queue*
for an object if, in every execution satisfying the implementation's
precondition: (C1) every element pushed is popped at most once and, if the
object is drained, exactly once; (C2) the operations on the object are
linearisable with respect to a sequential FIFO queue whose `try_pop` on an
empty queue returns empty, in an order that agrees with happens-before
(and with no clock: an operation another thread has finished, but that does
not happen before this one, may not be seen yet); (C3) elements pushed by one thread are popped in
the order that thread pushed them; (C4) the push of an element
happens-before the pop that returns it; (C5) nothing is ordered against
other objects. This is the contract of `decisions/0003`, option 2.

C5 is a limit a program can meet with nothing but queues. Of two threads,
one pushes to `a` and pops from `b`, the other pushes to `b` and pops from
`a`; both pops may answer empty, though each queue is linearisable. C2 speaks
of one queue, and linearisable queues compose only where the order they
agree with is one order in time, which happens-before is not.

## 2. The facts the analyses prove

**Fact T (topology).** For each queue object, the thread-instance walk
(`mlir/lib/WTC/Transforms/ThreadInstances.cpp`) computes what has to be an
over-approximation (section 6) of the set of threads that may execute each push and
each pop of that object over the object's lifetime, as a count on each
side: one or many. "One" means every execution of the program has at most
one thread calling that side of that object. The walk counts a spawn in a
loop as many, a function whose address is taken as callable by any thread
any number of times, an unresolved entry as many, a function called from
no known place as many; a counted spawn loop records the loop instead of
a count (section 5). The destructor is ordered after every operation: a
queue is destroyed by its owner after the threads that use it have been
joined, or it is a global destroyed after `main`. That is the program's to
keep. It is no claim about the element popped last, which the consumer may
read after it (Lemma 2).

**Fact O (ownership).** For a queue proved single-consumer, the borrow
analysis (`WTCBorrowAnalysis.cpp`) proves, for every pop of the object,
one of: (O-borrow) the program uses the returned `shared_ptr` only through
`operator bool`, `get`, `*`, `->`, comparison with null and the
destructor, keeps no pointer into the element past its next pop of the same
object, and calls nothing in that scope that may pop the object;
(O-transfer) the pop is `try_pop(T&)`, so the element is moved out and
nothing of the queue's is kept; (O-share) neither, in which case the
returned `shared_ptr` owns a copy of the element. `spsc_inline` is chosen
only when every pop is O-borrow or O-transfer and `T` is trivially
destructible.

**Fact R (run-time count).** Where a side's threads are all started by
one counted loop `for (i = c; i < n; ++i)` that spawns one thread per
iteration unconditionally, in a function that runs once, with the queue
built in that function before the loop and every store to `n` before the
construction, the number of threads on that side equals the value of `n`
read at the construction (`decisions/0005`).

## 3. Each implementation is a contract queue under its precondition

In these sketches an operation is before or after another, or has finished
when another begins, where the one happens before the other. Around a lifted
queue it may be read of the order of the barriers instead
(`docs/lifting.md`, "The order the mutex gave").

**Lemma 1 (spsc ring).** `spsc_ring<T>` is a contract queue whenever
exactly one thread ever pushes, exactly one ever pops, and no push is
made by the element's copy or move that another push to it is running.

*Sketch.* Elements are numbered by the producer; element `i` lives in a
fixed slot of a block (`runtime/spsc_ring.hpp`, "Design"). The producer
writes the slot, then publishes `push_pub_ = i + 1` with a release store;
the consumer reads `push_pub_` with an acquire load and reads slot `i` only
when `i < push_pub_`. The pair gives C4 for every element, and since the
producer writes slots in order and the consumer reads them in order, C1
and C3 hold. C2: take the linearisation point of a push at its release
store and of a pop at the acquire load that first observed its element
(or, for an empty answer, at the acquire load that returned the current
count); the single consumer reads elements in index order, so the
sequential queue matches. The slip (the consumer waiting, boundedly, for a
batch, and since 27 Oct only while `runtime/stream_gate.hpp` reads the
producer as streaming, plus a rare bounded probe) delays a pop's linearisation point but never moves it before the
element's publication and never answers empty while an element is
published: the empty answer is given only when the acquire load returned a
count equal to the consumer's own. Block reuse: the consumer announces that
it has left a block (`pop_pub_`, release) only after loading the block's
`next` pointer, and the producer reuses or inserts a block only after
acquiring `pop_pub_` past the block's end, so no slot is overwritten while
the consumer can still read it. The precondition is what makes the two
private states (`p_`, `c_`) single-writer; a second thread on either side
races on them, and nothing in the ring is defined after that. A push from
inside the construction of another push's element would find the
producer's position not yet moved on and build in the same slot, hence
the last condition (`runtime/own_push.hpp`).

**Lemma 2 (spsc ring, inline).** With `spsc_inline`, `try_pop()` returns
a `shared_ptr` that owns nothing and points into the slot; the element is
destroyed in place at the consumer's next pop or at the queue's
destruction. Under O-borrow the program's observable behaviour is that of
Lemma 1's queue returning a copy.

*Sketch.* By O-borrow the program reads the element only between the pop
and its next pop of the same object, and keeps no pointer past it; in that
interval the slot is not overwritten (Lemma 1's reuse rule, since the
consumer has not announced leaving the block) and not destroyed. The ring
destroys the lent element at the next pop or with itself. A use past the
queue's destruction by the popping thread is not O-borrow either. Where another
thread destroys the queue, the block with the element is handed to the popping
thread's place in a table and freed by that thread's pthread-key destructor
(`runtime/readers.hpp`), which runs when every frame of the thread is gone, or at
once if the thread has ended; that the thread popped, and which, the destructor
may read because it is ordered after every operation. The use lies in the frame
that popped, and that frame stays on its thread: a coroutine that is suspended
in the interval, and a program with a fused consumer, are refused. Every read the program
makes therefore returns the value the producer wrote, which is the value
the copy would have held. The difference that remains, when the element's
destructor runs, is unobservable because `T` is trivially destructible.
Under O-transfer the element is moved out, as with any implementation.

**Lemma 3 (spmc queue).** `spmc_queue<T>` is a contract queue whenever
exactly one thread ever pushes, and no push is made by the element's copy
or move that another push to it is running (as in Lemma 1).

*Sketch.* The producer alone constructs elements in the tail segment's
cells, in order, and publishes a prefix of them with a release store of the
segment's count `enq`; a full segment is published whole before the next
is linked (`runtime/spmc_queue.hpp`). A pop reads `enq` (or the consumers'
copy `seen`, stored with a release by a consumer that read `enq` with an
acquire) with an acquire and claims the cell at `deq` by a compare-and-swap
from `d` to `d + 1` only when `d` is below what it read, so `deq` never
passes `enq`, every claimed cell is published, and no cell is claimed
twice. C4: the element's construction happens-before the release of `enq`,
which happens-before the claiming pop's acquire. C2: linearise a push at
the publish that covers it and a pop at its successful compare-and-swap;
cells are claimed in index order per segment and segments in list order,
which is the push order. An empty answer is linearised at the read of
`enq` (or of `next`, for a drained full segment) that found nothing beyond
`deq`: then `deq` equalled `enq` and no later segment existed.

Segments are freed through hazard pointers, as in Lemma 4, with one
shortcut: a consumer's pop slot (`hazard::kPopSlot`) keeps the head segment
from one pop to the next, and a pop that finds the slot already holding the
segment `head_` names uses it without publishing again. That is sound
because a segment is retired only after `head_` has moved past it, and a
retired segment is freed only by a scan that finds no slot holding it: a
segment the slot has held continuously since it was protected (published,
then found still the head) cannot have been freed, so it cannot have been
reused at the same address and become the head again, and finding it the
head now means it is still the head and still protected. The slot is held
continuously only if nothing else writes it between the two pops and
during the taker. Pushes use other slots (`hazard::push_slot`, one per
level of pushes nested in elements' code) on every queue, so a push from
the taker (the element's move, or the destructor of
the object it is moved over) leaves the pop's slot alone; a pop from the
taker would overwrite it, and the element type's move, copy and destructor
must therefore not pop from a queue, the rule the general-purpose queue
already needs for the same reason. When another pop on the same thread
has written the slot in between, it no longer equals the head and the pop
publishes again. The element is never lent
(the shim does not choose `spsc_inline` here), so there is no Lemma 2
obligation.

**Lemma 4 (segmented queue, both forms).** `segment_queue<T, many>` is a
contract queue with no precondition beyond the destructor's ordering;
`segment_queue<T, one>` is a contract queue whenever exactly one thread
ever pops.

*Sketch.* A push takes its cell by fetch-and-add on the segment's `enq`
counter (`runtime/segment_queue.hpp`, "Design"), writes its element, then
marks the cell full with a release (store or compare-exchange); a pop
reads the mark with an acquire before the element, which is C4.

*Multi-consumer form.* A pop takes its cell by fetch-and-add on `deq`;
cells are consumed in index order per segment and segments in list order.
A pop that finds its cell unreserved waits briefly and then marks it
skipped, and the push that later takes that index moves on, so an element
never lands in a cell that has been passed; a pop that finds its cell
reserved waits for its mark, so a batch keeps its order (C3 for
batches), though not always its contiguity: a pop may skip a cell inside
the range a batch is about to take, before the batch takes it, and the
batch then keeps the cells before the skipped one, gives up the rest and
pushes them again, after cells other pushes may have taken. C3 allows
such a split and does not require one. C2 is the linearisability of the
fetch-and-add array queue this form follows, with these points: a push at
the fetch-and-add on `enq` that took the cell its element ends in, not at
its mark (a push that took an earlier cell and fills it after a later
push filled its own still comes first, and the pop that waits for it
returns it), or, for elements a push places in a segment it links itself,
at the compare-exchange that links it; a pop that returns an element at
the later of its fetch-and-add on `deq` and the fetch-and-add on `enq`
that took its cell (a pop can take a cell before any push has, wait, and
return the element of a push that takes the cell meanwhile, while a
concurrent pop answers empty); and an empty answer at its load of `enq`
that found every taken cell already claimed by a pop.

*Tests.* The sketches of this section are exercised on the interleavings
they rely on, with a thread held at a named point (the queues' `Hooks`, a
move of the element, a pop's taker): `runtime/test/lemma_rings_test.cpp`
for Lemmas 1 to 3 (a push not yet published, a consumer held inside its
pop while the producer laps the ring, a borrowed element across laps,
a consumer of the spmc queue held in its taker while another pops and
returns, and one held on the last cell of a segment that another drains
and retires) and `lemma_segment_test.cpp` for
the multi-consumer form (a held push is waited for, pushes ordered by the
cell they take, a pop that returns a push which took its cell after it
did, a segment kept for a held reader, a batch split by a skip) and the
single-consumer form (`head_moves_past_taken`: a push held in its cell
while the consumer takes the cells of many segments after it out of
order, then the head moved past every taken cell at once), each with
a stress run in which every empty answer is checked against the pushes
that had finished before the pop began, the single-consumer form's
included.

*Single-consumer form.* The pop takes no fetch-and-add: it takes full
cells in index order, and at a cell that is not full it walks on among the
cells pushes have taken to the first full one, keeps the cells it passed
as holes, looks at the holes again until the look finds no earlier full
one, and takes the earliest full cell out of order (the dequeue of the
Jiffy queue). C2 is shown without naming the linearisation, through the
characterisation of queue linearisability by forbidden patterns
("Aspect-oriented linearizability proofs", CONCUR 2013), in the simpler
form it takes when every value is pushed once and the pops are totally
ordered in real time, as the one consumer's are, by its program order:
such a history is linearisable if and only if no pop returns a value never
pushed or one already returned; no pop returns y while x, whose push
finished before y's push began, is returned by a later pop or not at all;
and no pop answers empty while some x, whose push finished before that pop
began, has not been returned by an earlier pop. (With no pop overlapping
another, an element that covers any part of an empty pop's interval and
was pushed before it began stays in the queue for the whole of it, so one
such element is the general condition's witness.) Elements are distinct
here (each lives in its own cell). The first condition holds because a pop
returns only a cell it saw marked full and takes each cell once: it moves
its head past a cell it takes in order and marks taken a cell it takes out
of order, and when it takes the earliest of the cells it passed, the head
moves at once to the next such cell or to where its walk stopped
(`move_head`), so the head never rests on a taken cell and no taken cell
is looked at again (in main since 26 Nov 2026, PR #72; before, the pop
stepped over the taken cells one by one). A cell whose push threw and
gave it up (`kSkipped`, also PR #72, `runtime/test/throw_test.cpp`) is
passed without an element: that push pushed nothing, so passing it
returns no value that was not pushed and leaves none behind. The other two follow from one fact:
if a push finished before a look at its cell began, the look sees the cell
full, since the push's fetch-and-add and mark are ordered before the pop's
acquire loads of the count and the mark. Hence an empty answer is given
only when every push that finished before the pop began has been returned,
and it linearises at the call's start. And if x's push finished before y's
push began, x took the earlier cell and x's mark is ordered before y's;
the last look over the holes, which follows the acquire load that saw y's
cell full, sees x's cell full unless x was returned already, so x is
returned first. Before 26 Oct 2026 this form answered empty at the first
cell that was not full even when a later push had finished, the third
pattern: in that window the substitution of `mpsc` for the general-purpose
queue, whose pop waits for such a cell, could add an empty answer the
program as written never gives
(`runtime/test/segment_queue_empty_test.cpp`).

Segments are freed through hazard pointers (`runtime/hazard.hpp`): a
thread protects the segment it reads with a sequentially consistent store
and a reload, and a segment is retired only after the tail and the head
have moved past it (the single consumer retires at most one a pop,
moving the tail past it first, `retire_one`), so no thread frees a
segment another may still read. That needs every exchange that moves the
tail to be sequentially consistent, a push's as well as the retiring
thread's: when a push has moved it, the retiring thread's exchange fails
and only reads that, and before C++20 (in C++17's wording and in RC11)
only a sequentially consistent move is then ordered between a reader's
reload and the scan. C++20 orders any move there, since its order on
sequentially consistent operations follows what they read and overwrote
through other operations too (model-checked under RC11,
`runtime/test/model`, `segment_one_retire`).
The elements themselves are moved into cells and out of them, so the
element's memory never crosses threads except as the queue's own.

**Lemma 5 (the general-purpose queue is a contract queue).** Immediate from
Lemma 4 with `many`.

## 4. The substitution preserves the program

**Theorem 1.** Let `P` be the program as written and `P'` the program with
some objects' tags changed by the compiler to implementations Lemmas 1
to 4 cover: `spsc` (`spsc_ring`), `spsc_inline`, `spmc` (`spmc_queue`) and
`mpsc` (`segment_queue` in its single-consumer form, its push the
fetch-and-add on the segment's counter that Lemma 4 describes), from the
general-purpose queue. If every changed object's new implementation has
its precondition satisfied in every execution of `P'`, then every
observable behaviour of `P'` is one `P` may have with contract queues in
place of its general-purpose ones; and if `P` is correct with any contract
queue, so is `P'`.

The theorem does not say that `P'` does only what `P` does on a given
machine. A program that rests on order between a queue and another object
(C5) may be right as written on x86-64, where the general-purpose push takes
its cell with a locked instruction, a full barrier, and wrong once the
queue is a ring, whose push is a plain store: a consumer that sets a flag
"asleep", looks at the queue again and sleeps, beside a producer that
pushes and then reads the flag, can sleep with an element in the queue. The
compiler neither refuses such a program nor warns of it.

*Sketch.* The programs differ only in the implementation behind each
changed object's operations, and each of these implementations is a
contract queue under its precondition (Lemmas 1 to 4), as is the
general-purpose queue without one (Lemma 5). Take an execution of `P'`. For
each changed object, C2 gives a linearisation of its operations consistent
with a sequential FIFO queue; replacing the implementation's internal steps
by those of a contract queue with the same linearisation yields an
execution in which every pop returns the same value or the same empty
answer (C1 to C3), and in which every push still happens-before the pop of
its element (C4). The program's own accesses are unchanged, and the
happens-before relation restricted to them is the one C4 gives, which is all
a contract queue promises (C5). Hence the execution of `P'` is, in its
observable behaviour, an execution of `P` with contract queues.

The proof needs the precondition, which is where the analyses come in.

**Not covered by a lemma.** The theorem says nothing about the
implementations and mechanisms below; each has tests (`runtime/test`,
`test/`), some an argument written elsewhere, and none a lemma here:

- the one-counter mpsc push (the `jiffy` tag, `segment_queue` built with
  `kOneCounter`), which takes its index from one counter for the whole
  queue and then finds the segment that holds it (`decisions/0004`), a
  push Lemma 4 does not describe;
- the bounded ring (`runtime/bounded_ring.hpp`, `wtc::bounded`), whose tag
  the specialisation rewrites as it does `wtc::queue`'s
  (`shim/bounded.hpp`), its settled forms (`spsc_settled`, `mpsc_settled`,
  `spmc_settled`) and the runtime of the lifted C queues built on it
  (`shim/c_queue.h`): the header states the ring's linearisability, and
  `docs/lifting.md` ("The contract", "What the bound guarantees", "C
  queues") what a lifted queue is faithful to;
- the rings of indices (`runtime/index_ring.hpp`, the `scq` and `wcq`
  tags): their pops and accepted pushes are linearisable, but a refused
  push may be justified by places that operations in flight still hold,
  which is not linearisable as a bounded queue (`runtime/README.md`), so
  they are not contract queues in the sense of Definition 2 when full;
  the wait-free ring departs from its paper's figures in places the
  header lists, and that paper's proof is of its own algorithm;
- the eventcount (`runtime/waiter.hpp`), for the waiting pops and for a
  wait lifted off a condition variable: its no-lost-wake-up argument is
  the two-fence argument in the header (`runtime/waiter.hpp`, "The lost
  wake-up, and the two fences that rule it out"), tested by forcing the
  window (`runtime/test/waiter_test.cpp`), not a lemma;
- the hazard pointers (`runtime/hazard.hpp`) beyond the reclamation rule
  Lemmas 3 and 4 use: the record pool, a slot per nested push, the
  records given back after a fork;
- the delegation of critical sections (`runtime/delegate.hpp`, the
  `wtc.delegate` operation), whose contract and legality proof are in
  `docs/delegation.md`;
- the lifting of a program's own queue classes and waits (`wtc::lifted`,
  `shim/lifted.hpp`), whose contract and legality proof are in
  `docs/lifting.md`. C5 is not enough there: the original was correct by
  the C++ standard, with a mutex that orders every two operations on the
  queue. The lifted operations add the barriers that keep this ("The order
  the mutex gave", and the argument for it, in that file).

**Lemma 6 (the precondition holds).** If Fact T gives one thread on a side
of an object, every execution of `P'` has at most one thread on that side;
if Fact O gives O-borrow or O-transfer for every pop, the obligations of
Lemma 2 hold. That no element's copy or move pushes to its own queue, which
Lemmas 1 and 3 also ask, neither fact states: it is an assumption on the
program, which a build with `WTC_CHECK` checks.

*Sketch.* Fact T is an over-approximation of the set of threads reaching
each operation, computed on the whole module under the
assumptions of section 6; the implementations' preconditions ask for
nothing finer than "one thread on this side", and the tag rewrite is
applied only where the walk gave "one" on every side the chosen
implementation requires (`WTCSpecialize.cpp`). Fact O is checked on every
pop the ownership analysis attributes to the object, including pops in
helpers called for several objects, each of which is checked for each
(`mlir/lib/WTC/Transforms/WTCBorrowAnalysis.cpp`, tests under
`test/Transforms/BorrowAnalysis`).

## 5. The tag chosen when the queue is built

**Lemma 7.** Under Fact R, the implementation selected at construction
(`spsc` or `spsc_inline` when the bound is at most one, else the static
verdict's) has its precondition satisfied.

*Sketch.* The bound `n` is loaded where the queue is built; every store to
`n` in the function precedes that load and `n`'s address goes nowhere
else, so the loop reads the same value; the loop spawns exactly `n`
threads on that side, unconditionally, once (the function runs once);
hence the side has at most one thread exactly when the load gave at most
one. The select is a plain value computed before any thread of that side
exists, so the chosen implementation is fixed before the first operation.
The object's every operation records the general-purpose implementation
for the purposes of later checks (`decisions/0005`), which is the
pessimistic answer and sound for them.

## 6. What the proof assumes of the analysis, and what breaks where

A reviewer should see each soundness obligation and the lemma it serves.

- **Thread instances have to over-approximate.** Any thread that may reach
  an operation has to be counted; what the analysis takes for granted to
  say so is in `docs/audit.md`. The walk treats a spawn in a
  loop, a spawn with an
  unresolved entry, a function whose address is taken, a function called
  from nowhere visible, and recursion as "many" (`ThreadInstances.cpp`).
  A missed thread breaks Lemma 6 and so the precondition of Lemmas 1 to 3
  and the single-consumer form of Lemma 4; the general-purpose queue is
  immune. The `std::thread` entry is read from the state object the
  constructor builds, and `_M_run`'s address in the vtable is exempt from
  the address-taken rule only because its one caller is the library's
  native start, which the walk models.
- **One module.** The walk sees the module it is given: a translation unit,
  or, in main since 23 Nov, several source files compiled apart and linked
  into one CIR module by `wtc-link` (PR #67, `docs/lifting.md`, "Several
  files"); "here" and "this unit" below are that module. A function with
  external linkage nothing here calls is a root for any number of threads,
  which is sound and what dedup's `Encode` shows (`benchmarks/apps/dedup`).
  Until 29 October that was all: a function this unit also calls, a queue
  another unit could name, and a queue handed to a function with no body
  here were counted from what was in sight, and a missed thread there
  breaks Lemma 6 as any other does. Now the last escapes wherever other
  code of the program may exist, and where
  other units may name this one's symbols the first is a root as well and
  the second escapes; a unit with `main`, linked with no library but C's and
  C++'s, is still
  taken for the whole program (`docs/audit.md`, "Still open").
- **Objects the walk cannot place.** A queue member reached through a
  pointer the walk cannot follow is keyed by its record type and offset,
  and its verdict is the union of the threads of every object the one
  constructor call builds; the tag is rewritten on that constructor, so it
  applies to all of them, and the union covers each. Precision is lost
  (two single-thread objects give many), soundness is not.
- **Ownership is checked per pop, syntactically.** A pointer that leaves
  the scope through a path the checker does not follow (a store the
  checker refuses, a call without a body) makes the pop not borrowed, which
  is the safe side; a pointer that leaves through a path the checker
  wrongly accepts would break Lemma 2.
- **The destructor is ordered after the uses.** The walk relies on the
  program's joins; a queue destroyed while a thread may still push to it or
  pop from it is a bug of the original program under any implementation, and not covered.
- **The counted loop's shape.** Lemma 7 holds only for the shape
  `decisions/0005` describes; any other shape keeps the static verdict, and
  so does a bound whose symbol anything else names (`docs/audit.md`).
- **Reclamation, in the runtime and not the analysis.** That no thread frees
  a segment another may still read (Lemma 4) needs every exchange that moves
  the tail to be sequentially consistent under RC11, the model the checker
  uses; until 23 Dec a push's was a release, and the checker found a run in
  which a segment was freed under its reader. It also needs one set of hazard
  records in the process, which modules loaded apart may not have: there a
  queue must not be passed (`runtime/hazard.hpp`), and `WTC_CHECK` aborts.

## 7. What is not claimed

- **Progress.** The substitution does not preserve progress properties in
  the strict sense and does not claim to: every unbounded implementation
  allocates when it grows (the rings of indices allocate nothing after
  construction, `runtime/README.md`), the general-purpose pop waits for a
  reserved cell, the spmc pop retries when another consumer claimed its
  cell.
  `decisions/0004` answers, per operation, what each implementation can
  wait for, and the lock-free check reports it. What is claimed is that a
  substitution never introduces a wait the general-purpose queue would not
  also have had: no consumer of the spmc queue waits for another, since the
  move of the element out of its cell (and, for the pop that returns a
  `shared_ptr`, its allocation) runs after the claim, holding nothing
  another consumer waits on (`runtime/test/lemma_spmc_liveness.cpp`). The
  ring's slip is a further wait, but bounded: it ends after a fixed number
  of pauses whatever the producer does, and since 27 Oct it is taken only
  while the producer streams, plus one bounded probe per up to
  `kProbeMax` catch-ups (`runtime/stream_gate.hpp`).
- **The element's destructor** runs at a different time under
  `spsc_inline`; the shim restricts that tag to trivially destructible
  elements, so the difference is unobservable.
- **Ordering across objects** (C5) is promised by no implementation of
  `wtc::queue`, the general-purpose one included since it became the
  segmented queue (22 Oct 2026). A program that rests on it is outside the
  contract, and the substitution can break one that worked (after Theorem
  1). Lifting is different: it replaces a queue that did promise it, and
  keeps it (`docs/lifting.md`, "The order the mutex gave").
- **The transfer form** has no observable difference from the shared form
  beyond the absence of an allocation; it is the program's own object that
  receives the element.
- **The waiting pops** add nothing to the argument. A `pop_wait` is a
  sequence of `try_pop(T&)` calls with waiting between them, which returns
  the first element one of them returns; it answers "none" only after it
  has seen the queue closed and a `try_pop(T&)` made after that found it
  empty (`runtime/waiter.hpp`). Each of those calls is the implementation's
  own pop, so C1 to C5 carry over, and the waiting itself touches only the
  waiter, which no implementation reads. What the waiter must add is
  liveness, not safety: a consumer asleep must be woken by any publish
  that comes after it last looked, which is the eventcount's fence
  argument, tested by forcing that window (`runtime/test/waiter_test.cpp`).
  The wait policy changes how long a waiting pop takes to return, never
  what it returns, and it is the same before and after a substitution:
  the tag and the policy are separate arguments of the constructor, and
  only the tag is rewritten.
- **The entry points.** Where the lowering calls `push_ring` or
  `try_pop_ring` in place of `push` or `try_pop` (`LowerWTCToCIR.cpp`), the
  queue is still asked: each tests the tag, runs the ring's code on a queue
  that runs the ring and hands any other to `push` or `try_pop`. The
  compiler only says which test comes first, so C1 to C5 hold whatever it
  knew. Without the test they would not: the object carries its tag, but a
  choice made at a call belongs to one copy of the function around it. An
  inline function or a template instance has a copy in every file that uses
  it and the linker keeps one, so this file's call would act on another
  file's queues (`test/Integration/shared_inline_function.cpp`).
- **Timing.** The slip in the ring and in the single-consumer segmented
  queue delays pops by a bounded number of pauses, gated on a streaming
  producer; the contract has no timing clause.
