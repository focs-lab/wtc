# Known defects

State as of September 2026 for the queue analysis, and October 2026 for the
layout passes (the section after "Still open"); the closed table and the
array entry below are updated to 28 October 2026, the translation-unit
entry to 29 October and, for the linking of several files, 28 November. The first review was of the
prototype before it moved into this repository; the sections below have since been worked
through, and each one now says what became of it. A defect is only marked
closed where a test would fail if it came back.

Read "Still open" and the October section before building anything on top of a verdict.

## Closed, with the test that keeps them closed

| Defect | What closed it | Test |
|---|---|---|
| A spawn inside a loop counted as one thread | thread multiplicity: a site inside a loop, or in a function that runs more than once, stands for many threads | `test/Integration/spawn_loop.cpp` |
| `main` was not a thread and its accesses were discarded | `main` and the functions global constructors run are thread roots | `test/Integration/main_pushes.cpp`, `unresolved-thread-context.mlir` |
| A parameter index was ignored, so a two-queue function credited everything to the first | parameters resolve through the call site of the instance, by index | `test/Integration/two_queues_one_worker.cpp` |
| Two queues on one thread through one function collapsed | same mechanism; there is no per-function cache to collapse them | `param-passed-multi-instance.mlir` |
| An unresolved access was dropped, turning "I don't know" into "nobody" | an unresolvable access poisons the queue's type; every queue of it becomes unknown | `unresolved-queue.mlir`, `queue-in-a-struct.cpp` |
| Function pointers and virtual calls were invisible | a function whose address is taken other than as a spawn entry is a root callable from any thread | covered by the same poison path |
| The spawn entry had to be a bare `cir.get_global` | the operand is traced through casts | `test/Integration/*` (the real shape) |
| Real `spawn` and `try_pop` were not understood at all | operands read through the calling convention; the hidden return slot is recognised | every `test/Integration` test |
| `try_pop` on real output segfaulted | `queue_pop` has a return-slot form, and a verifier that insists on exactly one form | `test/Integration/queue_example.cpp` |
| Lowering dereferenced an optional attribute and crashed | it diagnoses instead | `check-wtc` runs lowering over every analysis test |
| The verdict went to standard output and nothing could read it | it is an attribute on the IR, plus remarks | all of the above |
| Output order came from a hash map | insertion-ordered, and the two-queue test matches in order | `multi-queue.mlir` |
| No end-to-end example from C++ source | `examples/`, `tools/wtc-cc`, and `.cpp` lit tests | the tests themselves |
| A test used unordered matching that would accept swapped verdicts | ordered matching | `multi-queue.mlir` |
| The single-consumer queue's pop answered empty at a reserved, unfilled cell while a later push had finished: not linearisable, so substituting it for the general queue could add a behaviour (26 Oct) | the pop takes the first filled cell after it, out of order, and answers empty only when none is filled | `runtime/test/segment_queue_empty_test.cpp`, `lemma_segment_test.cpp` |
| The queue for one producer was a ring whose consumers took turns under one spin lock, moving the element inside the turn: a thread pool lost to the general queue (0.51× at eight workers, 1 µs tasks), and an element whose move takes a lock another consumer holds could deadlock (26 Oct) | replaced by `runtime/spmc_queue.hpp`: a consumer claims its cell with a compare-and-swap and moves the element out after the claim, holding nothing the others wait on | `runtime/test/lemma_spmc_liveness.cpp`, `spmc_queue_stress.cpp` |
| A queue operation inside an element's copy constructor, which a push runs, was nobody's (23 Dec) | an operation reached from inside a queue operation, or in a function no thread instance reaches and that is not dead, makes its type unknown | `test/Integration/element_copy_pushes.cpp` |
| A push through a pointer to member (`std::mem_fn`, `std::thread(&Q::push, ...)`) was not counted, and a declared topology it breaks was reported verified (23 Dec) | any use of an operation's symbol other than a call makes its type unknown | `test/Integration/push_through_member_pointer.cpp` |
| A queue handed to another file from inside `std::make_unique` or by a static's initialiser did not escape (23 Dec) | a call is judged by the function called, not by the name of the one it is in | `test/Integration/escape_in_library_template.cpp` |
| A queue handed out as a `void *`, or kept in a `std::atomic<void *>` another file names, did not escape under `-c` (23 Dec) | returns, stores through a parameter and globals are judged by whether they carry the address, not by type | `test/Integration/opaque_handle.cpp` |
| An element was lent although another thread destroys the queue while it is in use (26 Dec) | the element's block is kept until the reader's thread ends | `test/Integration/queue_destroyed_while_read.cpp`, `runtime/test/readers_test.cpp` |
| An element was lent although a `shared_ptr` that ends while it is in use destroys the queue (26 Dec) | only one that a pop returned is passed over | `test/Integration/queue_destroyed_by_the_reader.cpp` |
| An element was lent although the queue is destroyed while it is in use (23 Dec) | the queue's destructor, and freeing the memory it is in, end the borrow | `test/Integration/queue_destroyed_while_borrowed.cpp` |
| A tag was chosen at run time from a loop bound another file writes after the construction (23 Dec) | a bound another unit may name chooses nothing | `test/Integration/run_time_count_elsewhere.cpp` |
| A tag was chosen at run time from a loop bound written, after the construction, through an alias of its symbol or by assembly (23 Dec) | a bound chooses only if nothing names its symbol but loads and stores in sight | `test/Integration/bound_through_an_alias.cpp` |
| A linked file's own function of a library's name (`fputs`) was taken for the library's, which keeps nothing (23 Dec) | a name the linked files define is the program's | `test/Integration/library_name_redefined.cpp` |
| A constructor call rewritten in an inline function another file emits too -- a struct's constructor, a factory -- built that file's queues for one producer (23 Dec) | such a call is left as it is, and this file's callers get a copy of the function that is only theirs, where it is rewritten | `test/Integration/constructor_shared_with_another_file.cpp` |
| A spawn that takes its entry from a table of descriptors started none of them when one was another file's function (23 Dec) | the entries with a body here are counted | `test/Integration/spawn_entry_table_elsewhere.cpp` |
| An address left in a derived object handed over as its base, a container, a closure, copied bytes, a thrown pointer or a returned handle, and the queue did not escape (23 Dec) | the points-to sets are asked what the outside may name | `test/Integration/escape_to_another_file.cpp` |
| A field of pointers to queues, written through raw storage, a view of another type or a thread's `void *`, was resolved from the stores to it in sight (23 Dec) | a list of stores counts only where the points-to sets know of no other value | `test/Integration/field_written_unseen.cpp` |
| A function marked `__attribute__((destructor))` was not a thread root (23 Dec) | the module's destructors are roots, one thread each | `test/Integration/destructor_function.cpp` |
| A pointer copied with `memcpy` into memory from `malloc` was not a store of the field it becomes (23 Dec) | every field of the copied pointer's type may hold it | `test/Integration/pointer_copied_raw.cpp` |
| A batched loop took its mutex before the loop, so one that runs no section could deadlock (23 Dec) | the mutex is taken at the first section | `test/Integration/lock_batch_no_section.cpp` |

Two infrastructure defects were fixed before the move into this repository:
the build hard-coded one developer's home directory, and `shim/queue.hpp` did
not compile under any compiler because its move constructor was written
`= operator delete`.

## Still open

**What a verdict rests on (23 Dec).** A queue is counted from the walk of
the module's threads. An operation the walk cannot place makes its type
unknown, and so does a pointer read from memory that the points-to sets
know to be written where the walk did not look. When other code of the
program's may exist, a queue is kept only if those sets also show that no
such code can name it, and whatever they do not model counts against it.
Other code is a file linked with the module or, under `-c`, any file; a
symbol nothing here defines and no system header declares; a file loaded
with `dlopen`; any library it is linked with but those of C, C++ and the
compiler, which may load a plugin and hand it a queue (`wtc-cc` tells the
analysis their names; `wtc-opt` run by hand is told with
`other-libraries`); assembly that names a symbol of the module. Without
any, the program is whole: a library may hold a queue's address, but it has
no operation on one, and it matters only where the program takes a handle
back from it and builds several queues of the type.

What is taken for granted, and would make a verdict wrong if it failed:
libraries hold no code compiled from the program's sources or the shim;
they do what the models say (`LibraryModels.cpp`), a function of a
library's name being the program's if a linked file defines it, or, under
`-c`, unless a system header declares it or the language reserves the name;
an inline function or class is the same in every file (the one-definition
rule); a virtual call reaches only functions of the object's vtable; the
shim's functions hand the queue they are called on to nobody (the note in
`shim/queue.hpp`, `test/Integration/shim_hands_out_no_queue.cpp`), nor do
the runtime's calls of the system. Among several files an address leaves in
values, not in decisions: an integer the program converts one to and then
uses as an index, compares or tests is an escape, unless it keeps only the
bits the queue's alignment fixes, but the order of two pointers, the bucket
a library's hash table picks, and tests of bytes a pointer was copied into
are taken to tell nobody where a queue is; what is printed on the standard
output is read back by no file, unless one in sight names `stdout`,
`freopen` or `dup2`. A call made inside a system header hands a function of
the program's to nobody unless the models say so. The libraries of C, C++
and the compiler load no code that touches a queue, unless the program
names `dlopen`: what they load by themselves, a character set or a name
service, knows of none. And the program has no undefined behaviour of its
own, a data race included. What a later search finds outside these is a
defect; what it finds inside them is this paragraph's price.

**A lent element may outlive its queue (24 Dec; closed 26 Dec).** The consumer
may learn that it is done with the queue, say so by a flag, and still be reading
the element it popped last when another thread destroys the queue. The element
is the program's own by then; lent, it lay in the queue's memory and was gone.
Until 26 Dec the analysis asked whether the consumer had been joined, by a rule
with a list of exceptions, and hole after hole was found in that: a thread that
had nothing to do with the queue was joined, `exit()` was called through a
pointer, a handle was moved by the library. When a thread ends is not to be seen
in the program's text, so nothing is asked of it now. The runtime keeps the
block with the element for the thread that popped it, which frees it as it ends
(`runtime/readers.hpp`); the rest of the queue goes at once. What is left to the
analysis is the reader's own thread, where the queue may be destroyed by what is
called while the element is in use. Taken for granted: a frame ends on the thread
it began on. A coroutine suspended with an element in its hands, and a program
with a fused consumer (`docs/fuse.md`), lend nothing; a library that moves stacks
between threads is not seen. A thread that never ends keeps what it read last of
each queue, so past 8 MiB of such blocks a new queue is a plain `spsc`.

**One module is seen; the rest of the program is assumed, and partly
checked (29 Oct; several files in main since 23 Nov).** The analysis sees one
module: one translation unit, or several source files that `wtc-cc`
compiles apart and links into one CIR module with `wtc-link` (PR #67,
`docs/lifting.md`, "Several files"). Below, "this unit" is that module and
"other units" are the files of the program it was not given. What it
assumes of the others, and what it now enforces
(`test/Transforms/QueueOwnershipAnalysis/escapes.cpp`, `other-units.cpp`,
`test/Integration/wtc_cc_other_files.cpp`):

- *Enforced where the program has other code* (above; until 23 Dec,
  always). A queue that code outside this unit may name escapes: every
  queue of its type is unknown and keeps the general-purpose
  implementation, and a remark says how it gets out. The question is put to
  the points-to sets lifting uses (`PointsTo.h`), in which an operation or
  a function that is not modelled is the outside's, so that a way out
  nobody listed counts as one. Until 23 Dec it was a list of the ways out,
  and each look at it found more
  (`test/Integration/escape_to_another_file.cpp`). The class filters
  lifting uses are off here, since a pointer they drop would be an escape
  not seen. The work is bounded (`work-budget`); spent, every queue is
  unknown.
- *Enforced where other units share this one's symbols.* That is a unit
  compiled with `wtc-cc -c` (`open-world`); a unit without `main`, unless
  the rest of the program is listed; and, for the symbols they name, the
  object files, archives and shared objects `wtc-cc` links with it, read
  with `nm` (`named-elsewhere`, which is that list). A queue in, or
  reachable from, a global another unit may name escapes, as does one whose
  address is stored in such a global or that a function with external
  linkage returns or writes through a parameter. A function with external
  linkage another unit may call is a root standing for any number of
  threads, as an orphan is, even when this unit calls it too.
- *Uncalled in a whole program.* Where every file that may call a function
  by its name is known (a program with `main`, its other files listed, no
  file missing, no `dlopen` or `dlsym`, no assembly that names it), a
  function that nothing live refers to never runs, and neither do those only
  it calls: they are no root, and no thread's (since 24 Dec 2026; before,
  each stood for any number of threads). Live is what `main`, the global
  constructors and destructors, all global data (vtables, tables of
  pointers, `used`), a function with a section of its own and one another
  file names refer to, at any remove, by a call or not. So a verdict is
  about this program: a library checked through a small driver is checked
  for what the driver calls, and `open-world=true` asks about every caller.
- *Assumed.* A unit with `main`, linked with nothing but the libraries of
  C, C++ and the compiler, is the whole program: no other file names its
  globals or calls its functions, and a library, which has no operation on a
  queue, reaches
  one only through a callback, which is a root for any thread already, or a
  function the program puts in the place of the library's, which is one
  too. `wtc-opt` run by hand on such a unit that is then linked
  with other files of the program must be given `open-world=true` or
  `named-elsewhere`. A `-l` library built from the program's own sources is
  not seen. A call
  through a pointer is taken to reach this unit's functions or a library
  unless other units share its symbols.
- *Said aloud.* `wtc-cc --report-facts` prints, for every queue with a
  verdict, the threads it rests on and what was assumed and not checked: the
  functions that use a queue of its type and are taken never to run, and the
  assumptions above that hold for the whole unit. A verdict is as good as
  they are, and only someone who knows the program can say.
- *Not covered.* The other passes that run the same walk for questions of
  their own -- push batching, the layout passes -- do not add these roots
  or escapes yet, nor check a list of stores against the points-to sets;
  the borrow analysis acts only on a queue this analysis proved spsc, and
  inherits them.
  An escape poisons a type, not a queue: one escaping `queue<int>` keeps
  every `queue<int>` general.

**A queue built by a shared constructor is not specialised; an array of
queues is one queue.** A queue pointer loaded from a field, or from a slot or a
global written in several places, is followed to every write of it,
constant initialisers included, and an operation that may act on one of
several queues counts on each (`test/Integration/queue_via_struct.cpp`,
`one-of-field.cpp`). A queue that is a member of a struct or a heap object
is the place its constructor call builds, and that call carries its verdict
(`queue-in-a-struct.cpp`, `queue-on-the-heap.cpp`). One call that builds two
queues -- a struct's constructor run for two objects -- passes one tag for
both, so neither is specialised (`struct-constructor-shared.cpp`); the
elements of an array of queues reached with an index the walk cannot read
are one queue, every element together, whose verdict the one constructor
call carries to each element (`array-of-queues.cpp`). All the objects one
allocation site makes are one queue to the analysis: sound for counting,
since the threads of each are among the threads of all, but a per-thread
queue made in a loop is many producers' queue to it, and a declared spsc
there cannot be verified (`one-per-thread.cpp`).

**Defects of the lifting (23 Dec).** The same review found, each with a
program that shows it, that lifting loses a pointer kept in storage built
with placement new, and that an element whose destructor pops from another
queue corrupts memory. Both are open; lifting is off by default.

**The dialect carries no memory ordering.** The operations carry the
contract of `decisions/0003` (a push happens before its pop, each queue is
linearisable, each producer's elements stay in order) and the progress each
implementation guarantees (`decisions/0004`), but no ordering attribute: a
transformation that would move memory accesses across an operation has
only the contract's happens-before to go on.

**A queue orders nothing against other objects, and nothing says so where it
matters (26 Dec).** The contract withholds it (`decisions/0003`), and a
program written against `wtc::queue` that rests on it is outside the
contract; but on x86-64 the general-purpose push is a full barrier and the
rings' is not, so such a program can work as written and fail once
specialised. The usual shape is a flag beside the queue: the consumer sets
"asleep", looks at the queue once more and sleeps, the producer pushes and
then reads the flag, and both miss the other. Two queues are enough:
each of two threads pushes to one and finds the other empty. A program
that needs the order puts `std::atomic_thread_fence(seq_cst)` between the
push and the read, and between the flag's store and the pop. The compiler
gives no remark. Whether the rings should have the barrier by default is
not decided. The program's own queues, replaced with `--lift`, keep the
order (`docs/lifting.md`, "The order the mutex gave").

**The ring's block size was chosen by measurement, not derived.** Below a few
thousand slots the ring has a slow regime; `runtime/spsc_ring.hpp` records
what was measured and why the default is what it is.

---

## The layout passes, October 2026

`--wtc-false-sharing-diagnose` and `--wtc-align-by-owner` were reviewed
four times after their numbers were taken on memcached, the third and
fourth times on hand-written programs with known answers. Every defect
found is closed with a test that fails on the code before the fix; the
list, with the tests, is in `docs/corpus.md`. The ones that changed
verdicts: the walk lost a thread spawned through a helper's local; a goto
made every access in its function "repeated"; a thread-local global, a
stack slot of a function called twice, two spawns in the two arms of an
`if`, and overlapping byte ranges all gave `definite`; atomic
read-modify-writes and bit-field stores were not memory accesses at all; a
recursive function ran "once"; a thread with an access the walk could not
place still made a pair cold, which on memcached was 349 pairs; the
alignment pass raised the alignment of declarations, sections,
thread-local and weak globals; a goto in a caller, or in `main`, still
made single writes hot; a once-only read of a whole record widened the
same thread's once-only write; the escape check called every slot
published; and the start-up phase ended at a spawning callee's call rather
than inside it.

The heap-and-element round of October (heap objects by allocating call,
array elements by constant index or by the spawn loop's own, one element
per thread, elements the analysis cannot tell apart) was reviewed the same
way: 33 defects by three readings, the verdict-changing ones being a
loop-spawned thread whose every access was "repeated" even on the element
it owns alone, five ways a loop can hand an element to no thread or to
several while the analysis claimed one thread per element, a heap object
with two names and so two roots, a pointer global written through a
`global_view` or an alias, an entry lost through an integer round trip,
and a recurrence left unexpanded whose reach was treated as seen. All are
closed in `docs/corpus.md`'s section on heap objects and elements.

The one-of round (a pointer loaded from a slot, a global or a field
written in several places is one of the places the stores name; possible,
never definite) was reviewed by two readings: 15 defects, the
verdict-changing ones being a store through a bitcast of a slot the
listing missed, a record global's initialiser, a store through a `char *`
view, a union member written beside the one read, and the record's
address leaving as `void *`, all writes no listing saw; a candidate that
kept the storing thread's own element and so made pairs across elements
that no thread makes; and a wide access through a set widening the
thread's own narrow one to a definite pair. Closed the same way, in the
same section.

Still open for these passes, stated here and in `docs/corpus.md` rather
than in the remarks themselves:

**No notion of time.** A `definite` verdict says two accounted-for threads
repeatedly touch the two fields, not that they do so at the same time. A
spawn, a join, and a second spawn of the same worker are two threads to the
walk. This errs *unsafe* for a false-sharing verdict: a pair reported
between threads that never overlap costs nothing.

**No notion of a lock.** Accesses under one mutex are not seen as
serialised. On memcached a shared lock did not decide a pair by itself;
who writes, hand-offs and rate did.

**No notion of rate.** Repeated or once is all the walk can tell; a command
handler that runs a thousand times a second and one that runs once a day
are both "repeated". Every memcached pair was decided by rate, by hand.

**Objects it cannot name.** A field reached through a pointer the walk
cannot follow -- loaded from a slot, a global or a field written in
places it cannot all place, or whose object is written some other way,
from a `realloc`, from a callback's `void *` -- is counted as unidentified
in every summary, never guessed at: 4,265 accesses on memcached against
1,522 pairs. A pointer whose every source it can place is one of those
places, and a pair through it is possible, never definite (51 accesses on
memcached). Heap objects are named by the call that allocated them and array
elements by a constant index or the spawn loop's own; an element at any
other index is placed on its array without knowing which, counted apart
(678 on memcached), and every pair there is at most possible. Objects from
two allocations are never neighbours to the analysis, whatever the
allocator does: Phoenix `histogram`'s known false sharing, between the
per-thread histograms each worker allocates, is out of its reach.

**Placement across objects** is the linker's and the allocator's. The
analysis reports where fields lie within an object; which objects share a
line is checked with `nm`, one pair at a time.

# The original review

What follows is the review as first written, kept because the reasoning
matters and because the table above refers to it.

## The ownership analysis is unsound in three ways

The analysis counts how many threads push to each queue and how many pop, and
prints one of SPSC, MPSC, SPMC or MPMC. Substituting a specialised structure on
the strength of that verdict is not yet safe.

**A spawn inside a loop counts as one thread.** A thread id is handed out per
*static* call site, not per dynamic spawn. A loop that starts N producers
yields one id, and the queue is classified single-producer. That is the common
worker-pool shape, and getting it wrong introduces a race rather than merely
losing performance.

**The main thread is not a thread.** Only functions passed to the spawn shim
receive a context. A push from `main`, or from a function `main` calls
directly, is discarded with a diagnostic and never counted. If `main` pushes,
one worker pushes and two pop, the verdict is one producer against two
consumers when the truth is two against two.

**A parameter index is ignored.** Resolving a queue held in a function
parameter checks only that the block argument belongs to the function, never
which parameter it is, and takes operand zero of the call regardless. For a
function taking two queues, every access to the second is attributed to the
first.

Three further problems cost precision rather than correctness:

- Two queues reaching the same function on the same thread collapse: the search
  takes the first instance with a matching thread id and stops, so the second
  queue records no accesses at all.
- The recursion guard writes an empty value into the cache before computing,
  and entries derived from a poisoned one stay incomplete permanently. Results
  depend on traversal order.
- The call graph is built from symbol references, so function pointers,
  lambdas, `std::function` and virtual calls are invisible, silently.
- Thread lifetime is not modelled. Two threads that never overlap in time count
  as two. For the queue analysis this errs safe; for a false-sharing verdict
  it does not (see the October section).

## The dialect carries no concurrency semantics

The four operations are declared without traits, interfaces, memory effects or
verifiers. There is no memory ordering, no progress guarantee, no linearisation
point. An operation currently amounts to a tagged call: one attribute holds the
original function's name, another its original type. Nothing is expressed that
CIR did not already say.

Typing is inconsistent: the queue operations constrain their operand to the
queue type, while `lock` and `unlock` accept anything.

*28 Nov 2026:* the dialect has eleven operations (`WTCOps.td`); each
declares its memory effects and `ProgressOpInterface`, carries the
contract of `decisions/0003` and answers its progress per implementation
(`decisions/0004`); a `fallback_impl`, where present, is checked against
the function it names; `lock` and `unlock` take the `mutex` type. There
is still no memory-ordering attribute ("Still open").

## Lowering crashes on hand-written IR

All four lowering patterns unconditionally dereference an attribute that is
declared optional. Every ownership-analysis test constructs its operations
without it, so running the lowering pass over any of them crashes. This is not
hypothetical: a future specialisation pass will emit operations the same way.

## Lifting is fragile in predictable places

Operands are taken by index with no arity check. The element type for a pop is
recovered by casting the result type to a record and taking field zero, which
hardcodes an assumption about `std::shared_ptr`'s layout; a deviation produces
a crash rather than a diagnostic. Shim functions are matched by exact string
comparison against a record name, which will not survive templates or nesting.

## The analysis result goes nowhere

The classification is printed to standard output. Nothing is written into the
IR, no MLIR diagnostics are used, and analyses are not marked preserved. A
subsequent pass cannot read the result, so the pipeline stops exactly where
specialisation would begin. Output order is also unstable, because the results
are held in a hash map.

## The path from real C++, measured

Until September 2026 every test was hand-written IR and the passes had never
seen compiler output. They have now. What follows is measured, not predicted;
each claim carries the command behind it. The material is the prototype's own
deleted example, recovered from git history, in which one queue is written
and read by one thread each and a second is written and read by two each, so
the correct verdict is known in advance.

```
clang++ -std=c++17 -I shim -fclangir -emit-cir queue_example.cpp -o qe.cir
wtc-opt qe.cir --lift-cir-to-wtc
```

### Annotations survive, at every optimisation level

The earlier worry was that the shim functions, being `inline`, would be
substituted away along with the annotations the lifting pass looks for. They
are not. All four annotations are present on `cir.func` at `-O0` and at `-O1`,
and all six calls to the spawn shim remain in both.

The reason is structural rather than lucky: `-emit-cir` stops before LLVM IR,
and inlining happens in the middle end afterwards. At `-O0` the functions carry
`no_inline`, at `-O1` `inline_hint`, and in neither case has anything been
substituted yet. This risk can be struck off.

### Returning by value shifts every operand index

This is the one that breaks everything, and it breaks in two places.

`wtc::spawn` returns `std::thread` by value. A non-trivial return type is
passed as a hidden first pointer argument, so the call is

```
cir.call @_ZN3wtc5spawnEPFvvE(%ret_slot, %fn) : (!cir.ptr<!rec_std..thread>, !cir.ptr<!cir.func<()>>) -> ()
```

The analysis reads operand zero expecting a `cir.get_global` naming the thread
entry point. Operand zero is the return slot, so the lookup fails and the call
is skipped. All six spawns are skipped, no thread ever gets an identifier, and
the analysis prints nothing at all.

`queue::try_pop` returns `std::shared_ptr<T>` by value, with the same
consequence and one more: the CIR call now returns **void**, because the result
travels through the hidden argument. The lifting pass calls `op.getResult()` on
it, which on a zero-result operation is not a diagnostic but a segmentation
fault. Lifting the queue example crashes inside `LiftQueueCallPattern`.

`queue::push` is unaffected: it returns void already, so the queue really is
operand zero there.

### The mutex path works, start to finish

With no return values in play, everything lines up. The record type is named
exactly `wtc::mutex`, which is what the type converter compares against;
the annotations are in place; `lock` and `unlock` take the mutex as operand
zero and return void. Lifting the mutex example produces two dialect
operations. That is the first time any part of this project has consumed real
compiler output.

### What this adds up to

Half the pipeline is sound and the other half is blocked by one cause. Every
queue-side failure traces to operands being read by fixed index when the
calling convention put something else there. The shape of a fix is visible
from here: read arguments through the interface that already accounts for
this, and treat a call with no result as a case to handle rather than one to
assume away. None of that is attempted in this document; it is the work, not
the diagnosis.

## Infrastructure

Fixed before the move into this repository:

- The build hardcoded one developer's home directory for the Clang and ClangIR
  headers, and linked five static libraries by absolute path.
- `shim/queue.hpp` did not compile under any compiler: the move constructor was
  written `= operator delete`.

Those three were the sharpest observation in this document and all three are
now closed: there is an end-to-end example from C++ source, the tests cover
cases the code got wrong rather than only the cases it handled, and the
unordered match is ordered. See the table at the top.
