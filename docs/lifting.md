# Lifting the queues programs write themselves

Until 29 Oct 2026 the compiler saw only queues written against the shim,
`wtc::queue`; a program had to be ported to it. Real programs write their
own: a class that wraps a standard container under a `std::mutex`, with a
`std::condition_variable` to wait on. `--wtc-lift-locked-queues`
(`mlir/lib/WTC/Transforms/LiftLockedQueues.cpp`) recognises such a class in
CIR, proves the substitution legal, and replaces the class's operations
with those of `wtc::lifted<C>` (`shim/lifted.hpp`), a thin layer over
`wtc::queue` and its blocking forms. From there the pipeline is the one ported code takes: the
lifting pass raises the push and pop to `wtc.queue_push` and
`wtc.queue_pop`, the topology and ownership analyses run unchanged, and
`--wtc-specialize` rewrites the constant tag that `wtc::lifted<C>::construct`
passes, as it rewrites `wtc::queue`'s. A class whose container is a
bounded ring of its own, such as spdlog's, becomes `wtc::lifted_bounded<C>`
over `wtc::bounded`, a queue with the ring's exact capacity and its
answers to a full queue ("The bound").

## Opt-in

Since 1 Nov 2026 the substitution runs only when a build asks for it:
`wtc-cc --lift`. Without it, `wtc-cc` compiles the program's own queues
as written; `--no-lift`, which turned the substitution off while it was
the default, is still accepted and is now the default. `wtc-opt` runs the
pass only when `--wtc-lift-locked-queues` is given, as before.

The reason was how the proof decided that nothing outside the class
touches the container. It decided by the program's types, taking the
module for the whole program as far as the class goes, a closed-world
rule, not by following where the object itself goes. Reviews of the
substitution's faithfulness kept finding programs that reach the object by
a path the types do not show: a pointer made an integer, a pointer to a
function that returns the object, storage another file hands over. Each
finding was closed by another refusal, and the next review found more of
the same kind (20, then 11, then 9). In main since 23 Nov 2026 (PR #67)
the rule is an escape analysis that follows the object's address instead
(condition (f) below; since 30 Nov 2026 the inclusion-based points-to sets
of `mlir/include/WTC/Transforms/PointsTo.h`), and
the findings of the last review are closed ("Findings of 1 Nov 2026",
below). The substitution stays a choice a build makes until the analysis
has had a review of its own, and the tests that exercise it pass `--lift`.

## The contract

The claim is that lifting is faithful: every run of the lifted program is,
in everything the contract lets a program observe, a run the original
program allows. Nothing is claimed outside the contract, and every way in
which a lifted program is known to differ is listed below, with the
remark by which the pass refuses each shape it cannot keep.

What the contract takes as given:

- **The whole program.** The module the pass sees is the program, as far
  as the class goes: it has `main`, it is not compiled to be linked with
  files the pass does not see (`wtc-cc -c`), no file linked with it names
  the class, every member function of the class it declares has its body
  there, and, when any file is linked with it, its own code keeps the
  object out of that file's reach (condition (f) below). A library `-l` finds in
  the system's directories is taken to hold no code compiled from the
  class; every other file linked (an object file, an archive, a shared
  object, a versioned one, a file `-Wl,` names, a library `-l` finds in a
  `-L` directory) is listed with nm, and an argument `wtc-cc` does not
  read (a response file, `-Xlinker`, a library it cannot find) makes the
  world open.
- **A race-free program.** The original has no data race and does not
  depend on timing: how long a thread sleeps or waits, or the order in
  which the scheduler runs threads, is not behaviour it can rely on.
- **A program free of undefined behaviour.** Its pointers reach only the
  objects they were formed from, its unions are read as C and C++ allow,
  and so on ("Assumptions", below): the proof follows what the program
  does, and a program whose behaviour is undefined may do anything.
- **Observable behaviour.** What the program writes, its exit status, and
  the values its functions compute: in particular the elements a pop
  returns, whether a try-pop or a closable pop found one, and the order in
  which a consumer receives them.
- **The queue's semantics.** Under its mutex the original class is a
  linearisable FIFO queue. The substitute is linearisable and FIFO per
  producer, and each push happens before the pop that returns its element
  (`decisions/0003`).
- **The order the mutex gave.** Two operations under one mutex are ordered
  whatever they answer, and so is what their threads do before the first
  and after the second. A program correct by the C++ standard may rest on
  that between the queue and another queue, or a flag, so the substitute
  keeps it ("The order the mutex gave", below). The answers of all the
  lifted queues of a program, taken together, are answers their mutexes
  allow.

Known differences, outside the contract:

- **Failure ends the program.** The original's push could throw
  `std::bad_alloc` from the container, and an element's move or copy could
  throw out of a push or a pop. The substitute's allocation failure, and
  an element's move that throws out of a pop, or into a bounded ring, end
  the program (`shim/queue.hpp`, `runtime/element.hpp`).
- **An element's own move and assignment leave the mutex.** The original
  ran them inside its critical section, one at a time; the substitute runs
  them on the pushing and the popping thread, at the same time as others'.
  State they share between elements must have a lock of its own or be
  atomic. A class whose operations run code of the element's that writes a
  global, or counts behind a pointer the element keeps, is refused, unless
  the function that does it takes a lock; other sharing, and code in another
  object file, is not seen.
- **An element that cannot be made empty** (no default constructor) is
  assigned to the pop's destination while the queue holds its cell, and
  what the assignment runs, the old element's destructor among it, must
  pop from no lifted queue (`shim/lifted.hpp`, `pop_then_assign`). Any
  other element's may, as the original's could.
- **Element lifetimes.** The substitute moves an element a different
  number of times than the container did, and frees its own memory on its
  own schedule. A program whose element's constructors or destructor have
  effects it observes (a count of moves, a log line per copy) can tell. A
  pop may make an empty element first, by the default constructor, which
  the original did not run there.
  A push holds the element on the pushing thread's stack for a moment,
  which one of megabytes may not have room for.
- **Wake-ups.** The original woke a waiter on every push, or every waiter
  at once; the substitute wakes one registered sleeper per push. Only
  timing tells.
- **A bounded ring's capacity above 2^30** ends the program when the queue
  is built ("The bound", below), and its overrun count is approximate
  while an overrun is in flight; the class's getter lifts only where the
  count is handed back and decides nothing.

### The order the mutex gave

Until 26 Dec 2026 this file listed among the known differences that an
operation that passes no element orders nothing. That was no difference to
allow: the program it changes is correct, and was found by an ordinary
shape, a consumer that sets "asleep", looks at the queue once more and
sleeps, beside a producer that pushes and then looks whether it sleeps.
Lifted, both could miss the other, and the consumer slept for good with an
element in the queue.

**What a correct program may rest on.** Critical sections of one mutex are in
one order, and each happens before the next ([thread.mutex]). So of two
operations on one queue, what the first one's thread did before it is seen by
the second one's after it, whether or not either had an element to pass:

| one thread | the other | both cannot be |
|---|---|---|
| `a.push(1); b.try_pop()` | `b.push(1); a.try_pop()` | both pops found nothing |
| `q.push(1); s = asleep` | `asleep = 1; q.try_pop()` | `s` is 0 and the pop found nothing |
| `x = 1; q.try_pop(); r = y` | `y = 1; q.push(1); s = x` | `r` and `s` are 0, though both operations succeed |

`x`, `y` and `asleep` may be atomics read and written relaxed: it is the mutex
that orders them. What a program may **not** rest on is a mutex as a fence
beside a thread that does not take it: two threads that pass through two
different mutexes are ordered by neither. The substitute orders those too,
which takes nothing from the program.

**Why the runtime's queues do not give it.** Each is linearisable alone and
orders a push before its pop. The push of the ring ends with a release
store, which may wait in the processor's store buffer while its thread reads
the next object, on x86 too; and a pop reads the count before the store the
thread made ahead of it is seen. Linearisable queues compose only where "came
before" is one order for all of them.

**What restores it** (`runtime/mutex_order.hpp`): a sequentially consistent
fence before each operation and one after it. All such fences are in one
order S. Give each operation the stretch of S between its two. If the stretch
of A ends before that of B begins, B's loads see A's stores or later ones
(two fences ordered in S, [atomics.order]), so B sees A as finished: this is
all "finished before it began" is used for in the lemmas of
`docs/correctness.md`, and each queue is linearisable with its operations'
points inside their stretches. The points of all operations of all queues
then lie on one line, S. Take as the order in which the original's sections
took each mutex the order of their points. What A's thread did before A comes
before A's first fence, what B's did after B comes after B's last, and A's
point before B's puts the one fence before the other in S: so B's thread sees
what A's did. No read of the lifted program contradicts the order chosen, for
any chain of operations on any queues, and the run is one of the original's.

**On x86-64 one fence an operation is enough,** and it is a locked
instruction. Stores there are seen in the order they are made, by all other
threads at once, and loads are made in order; only a load passes an earlier
store. An operation needs a barrier from the stores before it to the read
that decides its answer, and from the store it is seen by to the loads after
it. A push nothing refuses reads nothing to decide: a barrier after it (the
one it makes to look for a sleeper, where its class has a pop that waits). A
pop, and every operation of a bounded queue, may be refused by what it
reads: a barrier before it. What a bounded operation is then seen by is a
locked instruction and so a barrier, as is the claim of an element where
several threads pop; with one consumer no answer of another thread's depends
on what the pop of an unbounded queue writes. The fences are in
`wtc::lifted` and `wtc::lifted_bounded`, around the queue whatever its tag,
and in the C queues' operations, whose counts of the operations under way
are locked instructions at both ends already.

**A lifted wait** has the barrier where it took the mutex, and the sections
that still take it have the mutex's own: glibc takes and gives up a mutex
with a locked instruction. That is a property of x86-64 and its C library
and not of a mutex in C++. Elsewhere a lifted wait is not claimed to keep
this order (the queues are, by the fences on both sides).

**What the argument does not cover.** Fences order what threads see and do
not make an empty answer *happen before* a push, in the words of the C++
model. Plain memory ordered by nothing but such an answer (a thread writes
`x`, finds the queue empty and says so in a relaxed flag; another pushes,
reads the flag, then reads `x`) is therefore formally a race in the lifted
program. The compiler makes it after the front end has read the source, no
pass of LLVM's moves a memory access across the barrier, and on the
processor the order holds; but ThreadSanitizer, which knows nothing of
fences, may report it (`wtc-cc --lift --tsan`).

**What it costs.** Much of what lifting gained where one thread does nothing
but push and another nothing but pop. A push has to wait until its store is
seen, and the line it writes is the consumer's. A class with a pop that
waits paid for the push's barrier before. The timed results in the README
are from before the barriers.

**What could be left out.** The barrier matters only to a thread that
reads, between this operation and its next barrier, something another thread
writes. The check `--wtc-batch-pushes` makes of a loop (nothing between two
pushes synchronises or may wait) says so for a run of pushes, which then
needs one barrier, after the last. Not built.

Tests: `runtime/test/mutex_order_test.cpp` runs the three shapes and the
bounded queues' on every tag, and again without the barriers, where it must
catch each; `test/Integration/Lifted/order_between_objects.cpp` and
`LiftedWait/order.cpp` run them through the compiler.

### Refusals

Every refusal names the condition it fails, (a) to (f) below. Refusals
added on 30 and 31 Oct 2026, after two reviews found shapes the first
version lifted unfaithfully:

| remark | the shape | what lifting it did |
|---|---|---|
| (f) the unit is compiled to be linked with files the pass does not see | `wtc-cc -c` | another file's copy of the class's inline member functions, compiled as written, used the storage that holds the substitute's pointer |
| (f) a file linked with this one names C | an object file, archive or shared object linked by `wtc-cc` defines or references a member function of C, or a function that takes or returns C | as above: the linker keeps one copy of each inline member function for the program, the lifted one or the original |
| (f) the module has no main | a unit that is not the program | as above |
| (f) C::f has no body here | a member function defined in another unit | as above |
| (f) an object of C may be reached by code the pass does not see: the global G, which a file linked with this one names, may hold it | with any file linked, a global that file names, or one only declared here, that may hold the object's address | the other file's copy of a member function, inlined at `-O2`, left no symbol naming C, and read the substitute's pointer as the container (31 Oct; a type-based rule until 6 Nov) |
| (f) ... F hands a value that may point to it to G, which has no body here; ... F takes a value that may point to it from G | with any file linked, the object's address, in whatever type (`void *`, an integer, the bits of a pointer slot, a base class, a field of a struct), handed to a function with no body here, or the object built in storage such a function returns | as above, the object handed to the other file as `void *` (31 Oct), and the findings of 1 Nov |
| (f) ... a file linked with this one names F, which may be handed it or hand it back; ... F, whose address may reach code the pass does not see, ... | with any file linked, a function of this module the other file calls, or may call through a pointer it can reach, whose parameters or result may carry the object's address | as above (31 Oct, 1 Nov) |
| (e) the container allocates with an allocator other than std::allocator of its element | `std::deque<T, A>`, `std::list<T, A>` or a `std::queue` over one, with A the program's own | the allocator bounded the queue (it threw after so many blocks, and the program counted the pushes refused) or counted what it allocated; the substitute allocates with neither, and refused nothing (31 Oct) |
| (a) F builds or destroys a local T, whose constructor or destructor may have effects of its own | a local object other than a lock or a duration, built inside an operation | the operation's body is replaced whole, and the object's effects went with it |
| (d) F starts the stop flag S other than false / indeterminate | a stop flag that starts true, is computed, or is left uninitialised by a constructor | the substitute starts open: a closable pop that returned false at once waited instead |
| (d) F notifies cv with the mutex held | a push or a close that notifies inside its critical section | a thread that saw the operation's effect under the mutex could destroy the queue while the substitute was still waking a sleeper (after the unlock, the usual form, the original itself touches the variable after that point, so a program cannot destroy it there) |
| (e) the std::queue's underlying container is neither a std::deque nor a std::list | `std::queue<T, X>` with X a container of the program's own, even one whose name carries `std::deque` | the check read the adapter's spelling; X's `push_back` may insert anywhere |
| (e) the element is built by emplace from an argument of another type than the container's | `q.emplace(i)` with `i` an `int` into a queue of `long` | the substitute's push received the argument as the element, and the build failed |
| (d) F waits with a time limit only for an element in a class that also closes | a bounded ring's `wait_for` pop in a class with a stop flag | the substitute's timed pop gave up at `close()`, where the original's took an element pushed before its time was up |
| "may overrun" where it said "never runs" (a member or parameter now unknown) | a policy member written by value-initialisation, `memcpy`, a pointer to member, a function with no body here, `calloc`, or a function another file calls | the overrunning push was pruned, the queue built without overruns, and the program aborted when the push ran |
| "may overrun" where it said "never runs" (the values read exactly) | a policy of an unsigned type (200 in an `unsigned char` was read as -56, 4000000000 in an `unsigned` compared signed), a conversion that changes the value (256 made an `unsigned char` was taken for 256), a member written through another member of a union that holds its record, any member when a file is linked (whose inlined code reaches records unnamed) | as above (31 Oct) |
| (e) the ring's F converts a value to a type that does not hold all of its values | a ring whose index wraps through a narrower type (`static_cast<unsigned char>(tail + 1) % slots`) | a conversion was taken for the identity; the original's tail went back to zero at 256, the substitute's ring did not, and its pops returned elements the original had overwritten (31 Oct) |
| (a) a queue may be reached by code the pass does not see: the global G, which a file linked with this one names, may hold it; (a) F copies a struct that holds the queue, passes a pointer to one to G, which has no body here, converts it to another type | a C queue inside another struct (`struct app { int id; struct chan q; }`) that another file reaches by name, or that is copied, handed to code the pass does not see or made `void *` | only globals of the queue's own type, pointers to it and arrays of them were checked: the other file read the substitute's pointer as the queue's index (31 Oct) |
| (a) G is initialised statically, not by init | the same struct holding the queue, initialised statically (`= { 1, { 0, 0, buf, ... } }`) | init never built the queue inside it, and the lifted program crashed (31 Oct) |
| none: the ring is built with no room | a C ring of zero slots, its count read at run time | the substitute, built with the slots minus one places, ended the program at init, where the original's pops answer "finished" (31 Oct) |
| (d) F wakes one pop at the last termination, with a signal, where the substitute wakes them all | a C termination that signals the pops' variable | with two pops asleep and a pop that does not pass the wake-up on, the original leaves one asleep for ever; the substitute's close woke both, and the program finished (31 Oct) |
| (c) F has an element put into V, which another thread may reach | a pop into a global, a member, an element of an array, a local captured by reference in two threads | consumers wrote one variable with no lock: a double free of a `shared_ptr`, a value older than the last (24 Dec 2026). With a bounded queue used as a channel, a push that waited for room returned before the pop that made it had written its element, and the producer read the old one |
| (e) F assigns the element to an object of another type | a pop of a `shared_ptr<D>` into a `shared_ptr<B>`, of a string into a `std::optional` | the build failed on the runtime's call (24 Dec 2026) |
| (e) the element's own code, which F runs with the mutex held, changes X, and nothing else guards that | an `operator=` that adds to a static total, a copy that counts itself in a plain `long` | the substitute moves elements without the mutex, and a total that is right with an atomic lost up to 7000 of 80000: a data race the original did not have (25 Dec 2026) |
| (d) the program may cancel a thread (pthread_cancel) | a consumer cancelled while it waits | the substitute's wait is no cancellation point, and the join after it waited for ever (24 Dec 2026) |
| (e) init converts its slot count, parameter N, to M bits | a C ring whose `size` is an `unsigned char` or a `short` under an `int` parameter | 260 slots, 4 in the original, were 260 in the substitute, whose pushes did not wait (24 Dec 2026) |
| (d) init takes the number of producers in a type that holds more than the substitute's int; init converts it; the end count is compared with it in a type that does not hold both | `UINT_MAX` or `SIZE_MAX` producers, for a queue that never finishes | the substitute's count was -1, and the queue finished from the start (24 Dec 2026) |
| `wtc-cc --unity`: a file means something else in the unity than compiled apart | an earlier file that leaves `#pragma pack` open, has a static of a name a later file declares `extern`, or adds an overload a later file's call prefers | the unit was compiled as one, and printed another size, another variable, another overload's output (31 Oct; the build stopped. In main since 23 Nov 2026 (PR #67) the files are compiled apart and linked as CIR modules, "Several files", and each means what it means alone) |

A move-only element (`std::unique_ptr<T>`, the common task) lifts: the
runtime's copying push is compiled for it but never called. A push of
the split layout (several producers, no overrun) no longer refuses as
full when other threads push and pop past the tail it read before it
reads the head: it refuses only once a third read finds the tail
unchanged (`bounded_push_steps split`).

## Findings of 1 Nov 2026

The review of 1 Nov 2026 confirmed the findings below: each of these
programs, built with `--lift` (the last, with `--unity`), behaved otherwise
than as written. Each is a test under `test/Integration/` that states the
program's output as written; it was marked `XFAIL: *` while the finding
was open. The first six were holes in the closed-world rule of conditions
(f) and, for C, (a), which the escape analysis closes (in main since 23
Nov 2026, PR #67; "Opt-in"): the class or struct is now refused, and the
test checks the remark that says why. The others are closed by rules of
their own, and the last by linking several files' CIR modules in place of
concatenating their sources ("Several files"); none is open.

| finding | the shape | what lifting it did | closed by | test |
|---|---|---|---|---|
| closed world: an integer through the coerced exception | with a file linked, the object's address leaves as an integer through `__builtin_bit_cast` (`std::bit_cast`'s body), the bits of a pointer slot loaded as an integer, which the "coerced" exception admitted when the load went to a function of this module; that function keeps it in a global, and `main` hands it to the other file | the other file, built at `-O2` with no symbol naming the class, turns the integer back into the class and reads the substitute's pointer as the container | the escape analysis: the bits, the integer and the call are one class with the object | `Lifted/escape_bits_cast.cpp` |
| closed world: pointers to functions in globals | a global another file may name holds a pointer to a function that returns the object, which is itself static; the search for the class in such globals' types did not enter function types | as above, through the pointer | the escape analysis: a function whose address reaches the other file is called by it | `Lifted/escape_function_pointer_global.cpp` |
| closed world: call results, placement new into foreign storage | the object is built by placement new in storage that another file hands over as the result of a call with no body here (a call's arguments were checked, not its result), and that file reads it by its own pointer | the other file reads the substitute's pointer as the container | the escape analysis: a result of such a call is the other file's | `Lifted/escape_foreign_storage.cpp` |
| closed world: `__cxa_atexit` forwarding | the object's address, made `void *`, registered with `__cxa_atexit` for a function with a body here, which the exception for a global's destructor admitted; that function hands it on to another file | the other file reads the substitute's pointer as the container at exit | the escape analysis: the registered argument is the callback's parameter, followed to the call | `Lifted/escape_atexit_forwarding.cpp` |
| closed world, C: a pointer to a function that returns a static holder | a static struct that holds the queue, and a global another file names holding a pointer to a function that returns the struct's address | the other file reads the substitute's pointer as the queue's index | the escape analysis, as for C++ | `LiftedC/escape_function_pointer.c` |
| closed world, C: storage from a call with no body here | the queue, or a struct that holds it, is another file's, reached here only through a function with no body here; its uses here are only the queue's functions | as above | the escape analysis, as for C++ | `LiftedC/escape_storage_from_call.c` |
| (e) `std::allocator` specialised by the program | `std::allocator<Item>` specialised for the program's own element type, which bounds the queue as `allocator_bound.cpp`'s allocator does; the name the check reads is `std::allocator` of the element | the substitute allocates without it and refuses no push | condition (e): a `std::allocator` of the element whose `allocate` or `deallocate` the module defines without calling libstdc++'s refuses | `Lifted/allocator_specialisation.cpp` |
| C: a union that holds the queue | a queue inside a union, read through the union's other member; the step to that member is not a step to the queue | the other member reads the substitute's pointer | condition (a): a step into a union that holds the queue, to another of its members, refuses | `LiftedC/union_holder.c` |
| C: a ring's narrow index | a ring whose indices are `unsigned char`, wrapping at 256 before the slot count, by `++` or by the `int` result of `(put + 1) % nslots` converted back; the C ring's evaluator takes the increment, and a conversion that loses values, for the identity | the substitute keeps every element the original overwrote | condition (e): an index of fewer than 32 bits that does not hold every value of the slot count refuses | `LiftedC/narrow_index.c` |
| `wtc-cc --unity`: header statics and tentative definitions | a header with an include guard and a static of its own (C or C++), whose second include the unit skips, so that the files share the static; or `static int x;` in two files, tentative definitions of one internal object in the unit (C11 6.9.2) | the files share state that each has its own of compiled apart; the check that each file means in the unit what it means alone does not catch it | the files compiled apart and linked as CIR modules ("Several files"): each file's statics are its own | `LiftedC/unity_header_static.c`, `LiftedC/unity_tentative.c` |

## Findings of 6 Nov 2026

A review of the escape analysis and of the link found 22 programs lifted
unfaithfully, and programs the link broke with no lifting at all. Each is a
test under `test/Integration/` that failed before the fix:

| finding | closed by | tests |
|---|---|---|
| library models: `pthread_join`'s result, a pipe written and read, `%p` by `snprintf` and `sscanf`, one memory file mapped twice, `strto*`'s end pointer, `memset`'s result, `on_exit`'s argument, a program function named like the C library's in another file | the models are deny-by-default: a short audited list, conversions of a literal format, files read and written, `pthread_join` given what the threads return; a name a linked file defines is the program's | `Lifted/escape_pthread_join*.cpp`, `escape_pipe`, `escape_sprintf`, `escape_mmap`, `escape_memset_result`, `escape_on_exit`, `escape_library_name` |
| lost indirection: a queue of queues popped into a local, a `va_list` handed to a helper, inline assembly | a pop's out-parameter receives the elements; a `va_list` holds its function's variadic arguments; assembly's operands escape | `escape_queue_of_queues`, `escape_va_list`, `escape_asm` |
| roots: a constant address, a global in a section of its own, a function alias another file calls, a global alias | constants join their globals; sections and `llvm.used` are roots; an alias is its aliasee | `escape_constant_address`, `escape_section`, `escape_function_alias`, `escape_global_alias` |
| one file, nothing linked: the container read through a pointer to the first member, through a pointer to member, a C queue read by offsetof arithmetic | the escape analysis runs with nothing linked, and a cast of a value that may point to the object to another type, or a pointer to one of its members, refuses (a) | `confine_first_member`, `confine_member_pointer`, `LiftedC/confine_offsetof.c` |
| `std::allocator<Item>` specialised as a class derived from the program's bounding allocator | what `allocator_traits` calls must be libstdc++'s | `Lifted/allocator_inherited.cpp` |
| `wtc-cc`: a versioned shared object, `-Wl,file`, `-l:name` and `-lname` in a `-L` directory, a response file | every linked file is listed; what the driver does not read is open world | `Lifted/escape_link_inputs.cpp` |
| the link, without lifting: an inline variable initialised once per file, an `extern` array of no size, common symbols of two sizes, an `extern template`, an alias of a static the front end did not emit, a macro of the program's reaching the runtime's header | "Several files" | `Link/*`, `Lifted/macro_before_runtime.cpp` |

A false refusal the review found is gone too (a local C queue's lifetime
markers, `LiftedC/local_lifetime.c`). Others remained, at the cost of
precision the field-insensitive analysis used until 30 Nov 2026 had: a
class that holds a container of elements that point back to it was one
class with them, and a C channel of channels handed as `void *` stayed
refused. They have not been measured with the points-to sets that
replaced it.

## The shape

```cpp
template <typename T> class shared_queue {        // g3log, shared_queue.hpp
    std::queue<T> queue_;  std::mutex m_;  std::condition_variable data_cond_;
public:
    void push(T item) {
        { std::lock_guard<std::mutex> lock(m_); queue_.push(std::move(item)); }
        data_cond_.notify_one();
    }
    void wait_and_pop(T& popped_item) {
        std::unique_lock<std::mutex> lock(m_);
        while (queue_.empty()) data_cond_.wait(lock);
        popped_item = std::move(queue_.front());
        queue_.pop();
    }
};
```

A candidate is a member of a class that also has a `std::mutex` member, on
which some function calls `push`, `push_back`, `emplace`, `emplace_back`,
`pop`, `pop_front` or `front`. The container's operations are still calls
in CIR, named by their mangled names, and the pass reads them by their
demangled base names; the locks are the constructors of `std::lock_guard`,
`std::unique_lock` and `std::scoped_lock` on the class's mutex, and the
critical section is what the cleanup that destroys the lock covers.

Every member function that touches the container, the mutex, a condition
variable or a flag must be one of five operations:

| operation | the body, after the lock is taken | becomes |
|---|---|---|
| push | `q.push*(v)` or `q.emplace*(v)`, `v` its parameter, which nothing else in the function writes; returns nothing or `true` | `lifted::push` (move) or `push_copy` (copy), as the original moved or copied |
| try-pop | `if (q.empty()) return false; out = q.front(); q.pop*(); return true;` | `lifted::try_pop` |
| blocking pop | wait until not empty; `out = q.front(); q.pop*();` | `lifted::pop_wait` |
| closable pop | wait until not empty or stopped; `if (q.empty()) return false;` then as try-pop | `lifted::pop_wait_or_closed` |
| close | `stop = true;` under the mutex, then `notify_all` | `lifted::close` |

A wait is the predicate loop, written either way: `while (cond) cv.wait(l)`
or `cv.wait(l, pred)`, whose predicate is a lambda the pass reads. Two
predicates are the same when their truth tables over "the container is
empty" and "the stop flag is set" are: `!q.empty() || stop`, `stop ||
!q.empty()` and the loop `while (q.empty() && !stop)` are one predicate,
and after it the test `q.empty()` and the test `stop && q.empty()` are one
test. `size()` compared with nothing (`size() == 0`, `size() > 0`,
`!size()`) is `empty()`; a count used for anything else refuses.

Constructors may build the container with its default constructor, and
must set the flag false, by a constant (a flag that starts true, is
computed or is left indeterminate refuses: the substitute starts open);
destructors destroy it. Inside an operation the only local objects built
or destroyed are locks and durations, whose constructors and destructors
do nothing else: the operation's body is replaced whole. Those calls become
`lifted::construct(&q, tag)` and `lifted::destroy(&q)`. The class keeps its
layout: the container's storage holds the pointer to the `wtc::queue`, which
nothing else in the program touches, as the proof establishes.

## The legality proof, and what each refusal says

Conservative throughout: every doubt refuses, and a remark names the reason,
prefixed by the condition it fails.

- **(a) Confinement.** The container is touched only by the constructor,
  the destructor and member functions each of which is one of the five
  operations. A function that is not a member (a friend, a free function
  over a public member), a member function of another shape, a copy of
  the object, and a step into a union that holds the object to another of
  its members (which reads the object's storage as that member's type)
  refuse.
- **(b) The mutex is held.** Every touch is inside a critical section of
  the class's mutex, and one operation's touches are all inside one: a
  check that lets the mutex go before it acts refuses.
- **(c) The mutex guards the queue and nothing else.** Any other member read
  or written inside a critical section, in an operation or in a member
  function of its own, refuses: the substitute has no mutex, and the
  program's other state would lose its lock. The stop flag is the
  exception the operations allow, and it must be set under the mutex.
  Where a pop puts the element is guarded too: the original wrote it with
  the mutex held, so several consumers could pop into one variable, and a
  thread that a later operation told of the pop could read it. The
  substitute writes it with no lock, and a pop into anything but **the
  calling thread's own** refuses ("Where a pop puts the element", below).
- **(d) Waits the substitute keeps.** A predicate loop on a condition
  variable, for "not empty" or "not empty or stopped"; every push notifies
  the variable the pops wait on; a close wakes every waiter; the stop flag
  is set only by a close and never cleared. Refused: a timed wait
  (`wait_for`, `wait_until`), a wait outside a loop, a push that does not
  notify, a pop that returns at the stop flag while elements are still
  queued (discard on stop), a `condition_variable_any`, a count
  (`size()`), which the lock-free queues do not keep linearisably, a
  notification made with the mutex held. A program that may cancel a
  thread (`pthread_cancel`, here or in a linked file) refuses for a class
  that waits: the original's wait is a cancellation point, the
  substitute's is none. (One found with `dlsym` is not seen.) A bounded ring (below) has more
  waits and counts of its own.
- **(e) FIFO at the two ends.** A `std::queue` whose member is a
  `std::deque` or a `std::list` (its type, not the adapter's spelling), a
  `std::deque` or a `std::list`, each with `std::allocator` of its element
  (an allocator of the program's own may bound or count what it holds,
  and the substitute allocates without it), and that allocator libstdc++'s
  (one the program specialises for its element, whose `allocate` does
  not call `__new_allocator`'s, refuses); in at the back, out at the front, the
  element pushed of the container's own type; or a bounded ring the pass
  reads from its member functions ("The bound", below). Refused: `back`,
  `pop_back`, `push_front`, `insert`, `erase`, `swap`, `clear`, a
  `std::vector`, a `std::priority_queue`, a container that is neither
  standard nor such a ring, `emplace` from an argument of another type.
- **(f) A closed world.** The class lifts only where the module is the
  whole program for it (the contract above): not with `open-world` (what
  `wtc-cc -c` passes), not in a module without `main`, not when a symbol
  in `named-elsewhere` (what `wtc-cc` lists, with `nm`, from the object
  files, archives and shared objects it links) mentions the class, and not
  when a member function of the class has no body in the module. A
  lifted member function differs from the original in what it does with
  the object's storage, and another unit's copy of it, as written, would
  read the substitute's pointer as a container.

  Symbols cannot show that a linked file leaves the class alone: its copy
  of a member function may be inlined where it is called (`-O2`), and
  then no symbol names the class. So, with any file linked, the module's
  own code must keep the object out of that file's reach, and an escape
  analysis decides it: the inclusion-based, field-sensitive points-to sets
  of `PointsTo.h` (`escapes()`), which replaced a unification-based
  analysis on 30 Nov 2026. Each flow keeps its direction: an assignment, a
  cast, a member or element step, a call's argument and the callee's
  parameter, a return and the call's result put what one value may point
  to into another's set, and a load, a store or a copy move sets between
  values and the fields of objects, which stay apart. The code the pass
  does not see is the outside, in two parts: the locations it can name,
  and one location for every value it makes. A location it can name is
  read by it, so what it holds is named too, and so is the rest of its
  allocation; it may be written with what the outside makes, unless it is
  a constant or the C++ ABI's data. The outside's roots are the globals a
  linked file names, those only declared here (but the C++ ABI's vtables
  and type_info) and those in a section of their own or kept by
  `llvm.used`; the parameters and results of the functions a linked file
  names, aliases included, and of a function with a body here that a
  linked file also defines; the arguments and results of calls of
  functions with no body here; the indirect calls whose callee may be the
  outside's, and the virtual calls that may reach a vtable only declared
  here; the parameters and results of a function whose address reaches
  it; inline assembly; any operation the analysis does not model that is
  handed an address; and a thrown exception. The library models are
  deny-by-default (in main since 23 Nov 2026, PR #67): a short, audited
  list of the C library's and libstdc++'s functions says what each does
  with its pointers, and in which direction (allocation, deallocation, the
  mutexes and condition variables, the string and memory functions,
  formatted output and input by the conversions of a literal format, files
  read and written, `pthread_join`'s result, a callback's argument), and
  any other function with no body here, or one a linked file defines under
  a name on the list, may keep and hand on what it is handed. The analysis
  runs whether or not a file is linked: with none, the system's libraries
  may still hand the object back. The class's own operations, whose
  bodies the rewrite replaces, are left out: a call of one hands it the
  object. The class is refused when the outside may name a location of
  the allocation a value handed to one of them as the object may point
  to, or when that value may be one the outside makes; the remark names
  the root that made it so, with its function and line, and the object,
  with what collapsed it if anything did. Within the module, a cast of a
  value that may point to the object to a pointer to another type (its
  first member, by `reinterpret_cast`), and a pointer to one of its
  members, read its storage without a member step the confinement sees,
  and refuse it under (a). On the applications of 30 Nov 2026
  (`benchmarks/results/2026-11-30-lift-coverage-pointsto/`) CTPL's
  `bench.cpp`, the CTPL model and ferret lift; g3log and spdlog's two
  programs are refused, each for the cause that note gives.

  The analysis has a work budget, the passes' option `work-budget`
  (`--wtc-lift-locked-queues=work-budget=N`, the same for
  `--wtc-lift-c-queues`; 0 for none), by default 200,000,000 steps per
  class or struct. A step is a constraint applied to a location, a
  location passed along a copy edge, a pair of locations a copy copies, or
  a byte a copy or a range scans (since 1 Dec 2026; before, the last two
  were not counted): the count is the same on every run of one module,
  whatever the host and its load, so a verdict never depends on a clock.
  The budget is asked before every step, so solving stops past it by at
  most one set passed along an edge, and a solve that ends past it counts
  it spent (since 2 Dec 2026): a class lifts only on sets completed within
  the budget. When the budget is spent, solving stops with the sets
  incomplete, and the class is refused: "the points-to analysis spent its
  work budget of 200000000 steps (the option work-budget) before its sets
  were complete, so code the pass does not see may name anything". A
  refusal is always sound. Solving also stops, with the remark of the
  4,096 bound, once the outside's set grows to "anything", since (f) is
  then decided. Set on 30 Nov 2026
  (`benchmarks/results/2026-11-30-points-to-budget/`): CTPL's `bench.cpp`
  needs 1,267,203 steps (158 times under the default), the CTPL model
  19,623, ferret 3,261, dedup 12,105, and g3log, refused for another
  cause, 99,694,276 (twice under it). spdlog's two programs need about 1.9
  and 2.1 billion before the early stop and now spend the budget, which
  brings their `wtc-cc --lift` builds from 225 s and 7.2 GB to 98 s and
  0.6 GB (the benchmark's driver), and from 220 s and 5.8 GB to 84 s and
  1.2 GB (the SIGTERM driver). With the solver's changes of 1 Dec 2026
  (`benchmarks/results/2026-12-01-spdlog-box/`; the steps counted as
  above), CTPL's `bench.cpp` needs 1,362,328 steps (147 times under the
  default), the CTPL model 23,167, ferret 3,543, dedup 17,522 and g3log
  30,001,236 (6.7 times under it); spdlog's two programs need 382 and 401
  million before the early stop and spend the budget, and their builds
  take 103 s at 0.6 GB and 77 s at 0.5 GB.

  The passes' option `explain` prints, for each class or struct, what the
  analysis did: its steps, what the outside held when the bound widened
  it, what collapsed objects (and how many vtables), and the functions
  whose values hold "anything". It decides nothing, and is how the next
  precision change is chosen.

The pass also counts, per class, every container operation and wait form
it saw (the "uses" remark), so that a refusal says what a class would need.

Both passes share the framework under `mlir/include/WTC/Transforms/`:
`Refusal.h`, the verdict and its remarks (every reason found is reported,
for a C struct as for a C++ class: the closed world, the first reason its
operations fail, and its confinement); `ClosedWorld.h`, conditions (f) and
the closed-world part of (a), with the symbol list read once; and
`CriticalSections.h`, the critical sections of a module (a lock object's
cleanup scope, a `pthread_mutex_lock` and its unlock), what each reads and
writes, and the calls made in it one level down, so that a member function
called only with the mutex held, such as BS::thread_pool's `pop_task`, is
seen under it (`wtc-opt --wtc-critical-sections` prints them).

### Who may free the queue

Under the mutex an operation is over when the next one begins, so the
thread that takes the last element, or finds the one just pushed, may
destroy the object at once. The substitute's operations overlap, and:

- a pop that took an earlier element may still be moving it out of its
  cell. Its hazard pointer holds the segment, and the destructor leaves
  such a segment to be freed when the pop lets go (`hazard::dispose`);
- a pop that waited, and every pop of a bounded ring, reads the queue after
  it has its element. It is marked while it is inside, and `destroy`
  waits until nobody is (`hazard::inside`);
- a push reads nothing of the queue once its element is visible, where the
  class has no condition variable. Where it has one, the original's push
  notifies it after the unlock, and a program that destroys the object
  before that is undefined as written.

A queue a program writes as `wtc::queue` keeps the first and the last of
these; what a waiting pop needs is in `shim/lifted.hpp` alone
(`runtime/test/destroy_test.cpp`).

### Where a pop puts the element

`bool try_pop(T& out)` writes the caller's object. In the original it did
so with the mutex held; in the substitute, after the pop has taken its
element and room for another push is visible. The difference shows only
to another thread that reads or writes the same object, so the pass asks
that at every call the object be the calling thread's own, in either of
two ways.

1. **By the points-to sets** of the analysis of (f), with no more
   solving: the object is a local, or memory a thread allocated, and
   nothing threads share leads to it. Followed from every global, what a
   thread or a callback is started with, the elements, what the outside
   names, and, where the module makes a pointer of an integer, every
   address it makes an integer of. For a C batch the cells the caller's
   ring points to are asked about too, in this way only.
2. **By the code of the caller**, where the sets are too coarse (they are
   the same for every call of a function, so that each `std::string` may
   point into every other one's buffer): the object is a local, and no
   operation that hands its address on, to memory or to code not seen, can
   come before the pop within one lifetime of the local. What comes after
   the pop is ordered after it by the thread itself. A local declared
   outside a loop and handed on inside it refuses, since the next turn
   pops into it again. A function called with the address is read, one
   called through a pointer or a vtable in each function the sets say it
   may be. A parameter of the caller is followed to every call of the
   caller, and refuses if a linked file may call the caller too; two
   arguments of one call that name the object refuse, and so does a
   function with a jump, a `setjmp`, a `getcontext` or a coroutine's
   suspension.

Four things are taken for granted.

- **A pointer the element keeps to itself is part of its value**, in a
  class of the library's or of the program's: a program that takes it out
  of the element (`c_str()` of a short string, `x.self`) and shares it
  before the next pop into the element reads what the pop writes.
- **The library's values hand on no address.** The member functions of
  `std::string` and `std::function` hand their object's to nobody, nor do
  those of the standard containers with `std::allocator`, an argument
  included where all they hold is numbers, strings and elements of the
  queue's type, whatever copy, comparison or hash of the program's they
  run on it. A container that may hold a reference (a
  `std::reference_wrapper`, a view), and one asked to build an element
  from several arguments (`children.emplace_back(parent, 5)`), are read
  like any function.
- **The element's own assignment does not publish the object it is run
  on**, nor is a closure that publishes its own address used through it
  once the next element is assigned over it.
- **An address is not rebuilt from bits taken by `memcpy`**: one made an
  integer by a cast is followed.

## Assumptions

Lifting is a soundy front end: it is faithful for every program that
meets the contract above and the assumptions below, and for no other is
anything claimed. This is the complete list of what the proof of
conditions (a) and (f) takes for granted (`PointsTo.h`,
`ClosedWorld.h`, `tools/wtc-cc`, `tools/wtc-link`); each says why it is
reasonable and what a program that breaks it looks like. Where an
assumption is sound, breaking it only refuses more; breaking any other is
a program the substitution may change, and a finding against this list.

What the substitution preserves, and what it does not, is the contract
("The contract", above: the whole program, a race-free program free of
undefined behaviour, the observable behaviour, the queue's semantics, and
the known differences listed there) and, for a bounded ring and a C queue,
"What a program may still see differently" and "What the substitution
keeps, and what it changes" below. The assumptions here are about how the
pass decides that a program is inside that contract.

- **The program is free of undefined behaviour.** A pointer is used only
  to reach the object it was formed from (or one it is
  pointer-interconvertible with), an integer made from a pointer is made
  back into a pointer to the same object, a union's member is read only
  as the one last written or through the type-punning C allows: the
  analysis follows what the program does with its values, and a program
  that reaches the object by guessing its address, or through memory it
  does not own, is outside the contract.
- **Context insensitivity (sound, imprecise).** The points-to sets keep
  one set for a function's parameters and result across all its calls,
  and one object for each allocation site, an alloca, a global or a heap
  call. They can only hold more than the program does, so they never miss
  a path; they refuse programs that are faithful to lift ("Known
  limitations", below).
- **A typed pointer moved by arithmetic stays in its element** (from "The
  program is free of undefined behaviour"). An array's elements are one
  location, at the first element's fields, so a typed stride stays at the
  field it was at ([expr.add]: arithmetic stays in the array, and a
  pointer to an element's member is not moved to another member by
  pointer arithmetic on the member's type). A program that steps a typed
  pointer from one member to another breaks it.
- **The layout rules (sound).** A union's bytes are one location, which
  stands for every byte of it, unless its members are only arrays of
  bytes and empty classes (std::aligned_storage's type, in which
  std::make_shared, std::promise and the nodes of std::unordered_map
  construct their objects): such a union is storage of bytes, laid out
  as its largest array, by the rule for storage of bytes that follows
  (since 2 Dec 2026); a pointer into it is not an element of that array,
  so a byte pointer's stride from it is one outside storage of bytes
  (since 3 Dec 2026). Storage of bytes up to 4,096 bytes keeps cells of
  a pointer's size apart, and a vtable's, a construction vtable's and a
  VTT's slots are apart. A record value is a temporary of its own type.
  A copy and a range follow every byte, from every offset a location
  stands for. Any of these, broken, only refuses more.
- **A byte pointer handed in walks its object; one the module makes from
  another type collapses it (sound).** A byte pointer's stride outside
  storage of bytes reaches every location of its object, which stay
  apart, when the pointer came in (a parameter, a load, a call's
  result); when the function made it from a pointer to another type (a
  cast, container_of, offsetof), the object collapses to one location,
  in storage of bytes too unless that storage spans the whole object or
  is a vtable's (along which only the C++ ABI's arithmetic moves): such
  a pointer is not an element of the array it lies in (since 3 Dec
  2026). Came in means a parameter, a load from memory, a callee's
  result, or the address of a member, a global or a local (a function's
  own parameter, not another block's argument); a local slot the pointer
  is kept in holds what its stores put there, a slot reached again from
  its own stores (`*--tmp`) adding nothing, unless the slot is used
  otherwise than loaded from or stored into (its address taken), or
  handed to a function of the module's with a body that only loads from
  it and stores into it what it does not reinterpret (a `T *&`
  parameter), followed through that function's own slot of it and the
  functions it hands it on to, eight deep (since 2 Dec 2026); a select
  or a conditional expression is followed through each value; anything
  else counts as made by a reinterpretation (since 1 Dec 2026; before, a
  slot reached again from itself counted as a reinterpretation, and an
  operation not handled as having come in). Both reach every byte;
  collapsing also merges what the fields hold.
- **Constructors and destructors are the program's code.** The rewrite
  replaces only the container's construction and destruction in them, so
  the analysis walks them as written, and a call of one hands it the
  object; the operations, whose bodies the rewrite replaces whole, are
  left out.
- **An object's vptr is a field of its own.** It is not merged with the
  object's other members: it holds only vtable addresses, which the front
  end stores and the program does not.
- **A vtable stored during construction is overwritten by the derived
  one.** A base class's constructor stores the base's vtable into the
  vptr, the derived class's constructor then the derived one; a virtual
  call on the object may reach the functions of every vtable stored
  there. One that can reach only a vtable only declared here (a class of
  libstdc++'s) is a call of code the pass does not see. One that can
  reach both a declared vtable and ones defined here goes to the module's
  functions only if every complete construction of the object was by a
  constructor that stores only vtables defined here:
  - a constructor is matched to the vtables it stores by its own body,
    the globals its `cir.vtable.address_point` operations name, never by
    a class's name;
  - a construction is complete when the constructor's object is not a
    `cir.base_class_addr` (the next item);
  - a constructor that reads a VTT (a class with virtual bases) counts as
    storing a declared vtable;
  - an object no complete construction is seen for stays the outside's,
    and so does one a constructor with no body here builds, which is
    handed the object.

  The assumption is that the virtual calls of a fully built object go to
  the most derived class's functions. A program breaks it by calling,
  from a base class's constructor or destructor, a virtual function the
  base's file defines, and handing it the object.
- **The front end hands a base's constructor its subobject through
  `cir.base_class_addr`.** The type filters and the rule for calls of a
  declared vtable's functions take a constructor call whose object is not
  a `cir.base_class_addr` for the construction of a complete object, and
  one whose object is, for a base subobject's. If the front end folded a
  base subobject's address, cast and cast back, into the operand of a
  complete object's constructor (a placement new on a base subobject), a
  complete object of a library class would be taken for a base's, and a
  call of its virtual functions for the module's. ClangIR does not fold
  them today; `test/Integration/Lifted/escape_abi_reuse_base.cpp` pins
  that.
- **The C++ ABI's data holds no object of the program's.** A vtable, a
  `type_info` and its name, a VTT, declared here and defined in a
  library, are no root: they are read-only tables of functions and
  strings. A program breaks it only by writing into one. The analysis
  takes this at its word (since 1 Dec 2026): a store or a copy through a
  pointer that may point into such data adds nothing to what it holds, so
  that a pointer the sets cannot tell from one into it does not make the
  library's tables hold the program's values. The same holds of every
  constant defined here, a string literal, a vtable, a construction
  vtable, a VTT, by "The program is free of undefined behaviour": writing
  into one is undefined, and the front end marks a global constant only
  when nothing initialises it at run time. So nothing a store of the
  program's may put there lands there, and the virtual calls read only
  the functions the front end put into the vtables.
- **A constant holds only the objects its type declares** (from "The
  program is free of undefined behaviour"; since 2 Dec 2026). The type
  filters take storage of bytes to hold an object of any class that fits,
  and a pointer converted to a pointer to a class from one to another
  type for a place where an object of the class may have been made (a
  placement new is such a conversion). Neither holds of a constant
  defined here, the same globals as above: a string literal, a `const`
  object the front end initialises at compile time, the C++ ABI's data
  defined here. Creating an object in the storage of a `const` complete
  object of static storage duration is undefined ([basic.life]); a string
  literal is such an object ([lex.string]); and the front end marks a
  global constant only when its type is `const` with no `mutable` member
  and neither a constructor nor a destructor runs on it at run time, or
  when it is the implementation's own read-only data. So a member
  function of a class reaches a constant only where the constant's type
  declares an object of that class, collapsed or not: a pointer into a
  literal that the sets cannot tell from one to an object of the class
  does not make the literal its `this`. A constructor call that the sets
  say may run on a constant still passes its class there, as it does
  anywhere; so does the conversion of a `type_info` defined here (`_ZTI`)
  to `std::type_info`, the object of a class derived from it, of which
  ClangIR gives no record; and an empty class's member functions take a
  constant as any object, a cast through `void *` included, since they
  are not filtered (the type filters, below).
- **The audited list, and deny-by-default for everything else.** A
  function with no body here is modelled only if it is on this list, and
  only by what the C library or libstdc++ documents it to do with its
  pointers; any other one, and one of these names that a linked file
  defines (the program's own), may keep and hand on what it is handed,
  and what it returns is the outside's:
  - fresh storage: `malloc`, `calloc`, `aligned_alloc`, `memalign`,
    `posix_memalign`, the global `operator new` forms,
    `__cxa_allocate_exception`, `fopen`, `fdopen`, `tmpfile`,
    `__errno_location`, the `__ctype_*_loc` functions, `strerror`,
    `getenv`, and DPDK's `rte_malloc` family; `strdup` and `strndup`,
    whose copy holds what the argument held. DPDK's ring, stack and
    mempool constructors (`rte_ring_create`, `rte_stack_create`,
    `rte_mempool_create`, the `rte_pktmbuf_pool_create` forms) are not on
    the list: they register what they make by its name, which
    `rte_ring_lookup` and the like find from any file, so it is the
    outside's;
  - deallocation, and functions that keep nothing and return nothing they
    are handed: `free`, `rte_free`, the global `operator delete` forms,
    `__cxa_free_exception`, `memcmp`, `strcmp`, `strncmp`, `strlen`,
    `strnlen`, `strcasecmp`, `strncasecmp`, `strspn`, `strcspn`,
    `fflush`, `fclose`, `fileno`, `feof`, `ferror`, `open`, `close`,
    `lseek`, `pipe`, `unlink`, `abort`, `exit`, `_exit`, `quick_exit`,
    `__assert_fail`, `__stack_chk_fail`, the clocks and sleeps (`time`,
    `clock`, `clock_gettime`, `gettimeofday`, `sleep`, `usleep`,
    `nanosleep`, `sched_yield`, `sched_getcpu`, `sysconf`, `get_nprocs`,
    `getpid`), the random numbers (`rand`, `srand`, `rand_r`, `random`,
    `srandom`), the mathematical and character functions, the pthread
    mutexes, condition variables (`pthread_cond_clockwait` included),
    spinlocks, read-write locks, barriers and attributes, `pthread_self`,
    `pthread_equal`, `pthread_detach`, `pthread_setaffinity_np`,
    `pthread_getaffinity_np`, the semaphores (`sem_init`, `sem_wait`,
    `sem_trywait`, `sem_post`, `sem_destroy`, `sem_getvalue`), the guard
    and unwinding functions (`__cxa_guard_*`, `__cxa_pure_virtual`,
    `__cxa_end_catch`, `_Unwind_Resume`, `__gxx_personality_v0`), and of
    libstdc++ `std::condition_variable` (construction, destruction,
    `notify_one`, `notify_all`, `wait`), `std::thread::join`, `detach`
    and `hardware_concurrency`, `std::thread::_State`'s destructor,
    `std::terminate`, the steady and system clocks' `now`,
    `std::this_thread::__sleep_for`, `std::ios_base::Init`, the throw
    helpers `std::__throw_*` and `std::exception`'s destructor;
  - copies, returned arguments and numbers read: `memcpy`, `memmove`,
    `strcpy`, `strncpy`, `strcat`, `strncat`, `stpcpy` and their `_chk`
    forms (the destination's memory holds what the source's held, and the
    destination is returned); `memset`, `strchr`, `strrchr`, `strstr`,
    `memchr`, `strpbrk` and `realloc` return their first argument;
    `strtol`, `strtoul`, `strtoll`, `strtoull`, `strtod`, `strtof`,
    `strtold` and glibc's `__isoc23_` forms return what the string's
    memory holds and store into the end pointer a pointer into the
    string; `atoi`, `atol`, `atoll` and `atof` return what it holds;
  - formatted output and input, by the conversions of a literal format
    (`%p` and the numbers are values, `%s` the string's memory, `%n`
    nothing; a format that is not a literal may format any of them):
    `printf`, `vprintf`, `fprintf`, `dprintf`, `__printf_chk` and
    `__fprintf_chk` write to files; `sprintf`, `snprintf` and their `_chk`
    forms write into their first argument's memory; `scanf`, `fscanf` and
    their `__isoc99_` and `__isoc23_` forms read from files, `sscanf` from
    its first argument's memory; `puts`, `fputs`, `perror`, `fwrite` and
    `write` write memory to a file, `putchar`, `putc` and `fputc` their
    argument; libstdc++'s stream insertions (`operator<<`,
    `ostream::write`, `put`) write their first argument and its memory;
    `read`, `fgets` and `fread` read a file into memory. What is written
    to files, and what is read from them, is the outside's, a file linked
    or not: a function off the list (`pread`, `recv`) or another process
    may read it back;
  - structures: libstdc++'s out-of-line `std::basic_string` members, the
    red-black tree's insertion, rebalancing, increment and decrement, and
    the list node's functions, which link and copy their arguments'
    memory into each other;
  - threads and callbacks: `pthread_create` (the function is called with
    the argument; what it returns, and what `pthread_exit` is handed, is
    what `pthread_join` stores), `std::thread::_M_start_thread` (the
    state's `_M_run`), `__cxa_atexit`, `__cxa_thread_atexit`, `atexit`,
    `at_quick_exit`, `on_exit` (the argument is the callback's second
    parameter) and `pthread_once`. A callback with no body here, or one
    the pass cannot name, is a call of a function with no body here.

  The list is short so that each entry can be checked against the
  library's documentation; a program that uses anything else (`mmap`,
  `shmat`, `pread`, `dlopen`, `dlsym`, `signal`, `sigaction`, `setjmp`,
  `qsort`, a library's callback interface) is refused if the object may
  reach it. A program breaks the assumption only if one of these
  functions does more than the list says, which is a finding against the
  list.
- **One address space, nothing shared with another process beyond what
  is modelled.** The object is in this process's memory and no other
  process maps it. `mmap`, `shmat`, `shm_open` and the like are not on
  the list: what they return is the outside's, so a program that keeps
  the object's address in shared memory, or maps one file twice, has it
  escape. A program breaks the assumption with memory shared in a way no
  call shows (a write to `/proc/self/mem`, a debugger, a mapping another
  process set up before `exec`).
- **No signal handler, `setjmp` or `longjmp` reaches the queue.**
  `signal`, `sigaction` and `setjmp` are not on the list: a handler
  handed to them is a function whose address reaches the outside, so its
  parameters and result are the outside's, and a `jmp_buf`'s memory is
  the outside's. A handler that calls the queue's operations, or a
  `longjmp` out of one (from a handler, or from a function an operation
  calls), interrupts it with the original's mutex held; such a program is
  outside the contract, as it is not race-free (the original's mutex is
  not async-signal-safe either), and the pass does not decide it.
- **Inline assembly does what it likes.** Its operands and results are
  roots, and memory it may touch through them is the outside's.
- **No member function is called, and no member reached, through a
  pointer to a class on storage that holds no object of it.** The
  inclusion-based sets (`PointsTo.h`) filter the object of a member call
  and the base of a member step, in C++, by the class: a call of a
  non-static member function and a member access are defined only on an
  object of the class or of one derived from it ([class.mfct.non.static],
  [basic.lval], [basic.life]). Storage may be reused for an object of
  another class, and is then that class's wherever its constructor ran or
  a pointer to it was converted from a pointer to another type (a
  placement new-expression is such a conversion, which the analysis cannot
  tell from a `static_cast`);
  storage of bytes may hold any class that fits (a constant's holds only
  what its type declares: "A constant holds only the objects its type
  declares"), a union any member's, and storage of no known layout
  anything. A `type_info` defined here (`_ZTI`) is an object of a class
  derived from `std::type_info`, one of the C++ ABI's, of which ClangIR
  gives no record, so it passes the filter of `std::type_info` and of the
  ABI's classes (`__cxxabiv1::`), and no other (since 2 Dec 2026; before,
  `typeid(*o).name()` on a type_info read from a vtable returned nothing).
  An empty class (ClangIR gives it a
  byte of padding and no other member) is not filtered at all: ClangIR's
  record of a derived class leaves an empty base out of its members, and
  an empty subobject may be at any offset, two of one class apart
  ([intro.object]), reached by a conversion, a cast through `void *` to a
  pointer-interconvertible base, or a pointer to a member function's
  adjustment (since 2 Dec 2026; before, it was looked for among the
  members, so its member functions lost the derived object unless storage
  of bytes began where it was). Classes are compared by name, so
  that a module `wtc-link` joined, which may keep one class as several
  record types, filters them as one: the name less the suffixes added to
  it, the ".base" of a base subobject's layout and the ".u<N>" by which
  `wtc-link` keeps a unit's record apart, stripped in any order. This may
  take two classes for one (two classes of anonymous namespaces of one
  name), which only lets more locations pass. A program breaks the assumption by
  calling a member function, or reading a member, through a pointer to a
  class at an address where no object of it was built, which is undefined
  behaviour.
- **A call reaches only a function of its type** (from "The program is
  free of undefined behaviour"; since 2 Dec 2026). Calling a function
  through a pointer to a function of another type is undefined
  ([expr.call]), so in C++, as the type filters, a call through a
  function pointer reaches a function of the module only if each of its
  parameters' types is the pointer's (records compared by name, as the
  filters compare classes; a variadic function or pointer is not
  compared). A call through a pointer to a member function passes the
  object as `void *` (the Itanium ABI's adjusted `this`), so a first
  parameter of that type is not compared. A virtual call
  reaches only a member function of the call's static class or of a class
  derived from it, one whose record may hold the static class as a
  subobject (a thunk's object is its overrider's class): a virtual call on
  an object of an unrelated class is undefined ([class.virtual],
  [expr.call]). So, too, is its callee read only from a vtable such an
  object may hold, during its construction and destruction too
  ([class.cdtor]): of a vtable group defined here (`_ZTV`, or a
  construction vtable, `_ZTC`, which a VTT hands a base's constructor),
  only an address point the module's `cir.vtable.address_point`s or VTTs
  name, the slot within that vtable, of a group whose class is the static
  class or derived from it, when the group has one class: the record of
  the object every constructor or destructor that stores one of the
  group's address points is handed (a record, not a name, which classes
  of anonymous namespaces in two files may share); any other
  object of known layout in the vptr's set is left out, and the outside's,
  the C++ ABI's, a declared vtable and storage of no known layout are kept
  as they were. C is left alone: it calls through a pointer of a
  compatible type, or of an unprototyped one. A program breaks the rule by
  calling a function through a pointer cast to another function type, or a
  virtual function on storage reinterpreted as another class.
- **A vtable is read only by the C++ ABI** (from "The program is free of
  undefined behaviour"; since 2 Dec 2026). A vtable group is no object of
  the program's: nothing in C++ names one, and the program reaches one
  only through a vptr, which the ABI reads. So in C++ a load, a range read
  or a copy of bytes through a pointer that may point into a vtable group
  defined here (`_ZTV`, `_ZTC`) reads nothing from it, unless it is one of
  the ABI's reads: a virtual call's slot (`cir.vtable.get_virtual_fn_addr`),
  a pointer to a virtual member function's slot (a function pointer read
  at a byte offset from the vptr), `typeid`'s `type_info`
  (`cir.vtable.get_type_info`, or the slot before the address point),
  `dynamic_cast`'s offset-to-top and a conversion's virtual base offset
  (reads at an address made from a loaded vptr, or whose origin is not
  followed: a block's argument, a select or a conditional's result). A pointer to a vtable is
  still a pointer: an object copied, or a vptr loaded, carries it. The
  outside, which the program may hand an object, reads what it likes. A
  program breaks the rule by reading a vtable's bytes itself, through a
  vptr it reads as data.
- **The outside calls a virtual function only on an object of its
  class** (since 2 Dec 2026). A function of the module whose address the
  outside reaches through a vtable defined here, and only through such
  vtables, is called by the outside with an object of the function's
  class or of one derived from it: its object (`this`) gets the objects
  the outside holds that the type filters pass for the class (an empty
  class and a `type_info` as for the module's own calls). This extends
  "The program is free of undefined behaviour" ("What the contract takes
  as given") from the module to code the pass does not see: a virtual
  call there on an object of another class is as undefined as one here.
  The outside's own storage (what it makes or allocates, the C++ ABI's,
  the runtime's) passes too, except for a class only the program's own
  files have code for, and there it passes where the module constructs
  an object of the class (a constructor or a placement new runs on it):
  the outside has no code that makes one, in storage of bytes it holds
  neither (a placement new there is making one), so for such a class
  storage of bytes, or of no known layout (an allocation of no type the
  analysis knows), the outside holds passes only where the module's own
  constructions or conversions put the class. A class counts as such
  when its vtables and the function have internal linkage (a class of an
  anonymous namespace, a closure type or a class local to a function of
  internal linkage, a template instantiated on one of these), or when
  they have vague linkage (`linkonce_odr`, `weak_odr`), the vtable's
  demangled name shows a closure type, an anonymous namespace or a scope
  inside a function, and the module is the whole program: no file of the
  program's is linked with it (`wtc-cc` gives no named-elsewhere or
  defined-elsewhere list) and the world is not open. Every file that
  includes the header of an inline function has code for its local
  classes and closures, so a linked file of the program's may make one;
  with none, the only other code is the system's libraries, and this
  extends "A library `-l` finds only in the system's directories is the
  system's" ("It is taken to hold no code compiled from the class") from
  the class to these classes. The function's other parameters, and a
  function the outside reaches otherwise (a function pointer it is
  handed), take what the outside makes, as before. A program breaks the
  rule by having code the pass does not see call a virtual function on
  an object of another class.
- **The outside reads a program-only object only through classes it can
  name** (since 3 Dec 2026). Code the pass does not see that is handed
  an object of a class only the program's own files have code for (the
  test of the item above, made on the class's name: an anonymous
  namespace's class, or, only in a module that is the whole program, a
  closure type, an unnamed class or a class local to a function, at any
  depth of template arguments) reads and writes only the object's base
  subobjects, at any depth, of classes it can name: `std::thread` handed
  a `_State_impl` built on a lambda reads its `std::thread::_State` base
  (its vptr and what the C++ ABI reads) and not the lambda's captures.
  It reaches the rest only through virtual calls into the module's code,
  which are analysed. This extends "A library `-l` finds only in the
  system's directories is the system's" in the same way as the item
  above: the system's libraries were compiled without the program's
  headers, so they cannot know where a member of such a class lies. The
  step by which a pointer into an allocation reaches all of it
  (container_of, a static_cast to the derived class) is taken only from
  those base subobjects: a part the outside is handed on its own (a
  pointer to it passed to code the pass does not see) gives it the
  outermost subobject around it of a class it can name, a member or a
  base at any depth, whatever starts there: it may reach a struct from
  its first member (pointer-interconvertible, [basic.compound]) and a
  containing object from a member by container_of. What lies outside
  every such subobject, the program-only classes' own members, it does
  not reach from it. The outside reads and writes the whole of the class
  it is handed (a pointer's static type at the call, or the type of the
  cell it reads the pointer from) at the location it is handed, whatever
  base conversions the module shows; and an object whose class shows no
  base the outside can name is read in full. The outside reads an object
  in full, as before, wherever it may copy its bytes without knowing its
  class: a call to code the pass does not see that is handed an integer
  too (a size; only an integer argument counts, so a size inside a
  struct the call is handed keeps the call typed), an argument that is a
  byte pointer or a pointer to anything but a class (a `void *`, a `char
  *`), the library models that copy, write, print or link memory
  (`memcpy`, `fwrite`, `printf`'s strings, libstdc++'s strings and node
  containers), a value the outside takes from the module as a function's
  result, and a pointer the outside reads from a cell that is not a
  pointer to a class: type-erased storage such as `std::function`'s
  `_Any_data` (a union), a `void *`. What it reads from those it reads
  as raw memory too.
- **No address is rebuilt from values selected by its bits.** A soundy
  assumption of its own. The analyses follow an address through what the
  program computes from it: the pointer, an integer made from it, and
  arithmetic and bitwise operations on that integer; any of these handed
  to code the pass does not see makes the object the outside's. They do
  not follow a value the program selects by such an integer, a digit read
  from a table at an index taken from the address's bits, or a branch on
  them, into the outside. Such a round trip is defined (C's provenance
  model, PNVI-ae-udi, and Clang's exposure semantics in C++ let an
  integer that equals an exposed address be made a pointer to it), so a
  program breaks the assumption by formatting a pointer that way and
  handing the text to code that parses it back and writes through it
  ("Known limitations"). Within the module itself the round trip is
  followed: an integer made a pointer that carries no address the
  inclusion-based sets know of may be any object whose address the module
  converts to an integer. `%p` and the other conversions of the list are
  values, and are followed.
- **A reinterpretation of the object is in the program's own code, or in
  libstdc++'s pointer casts.** The module itself may not read the object
  as another type. Refused, for a value that may point to the object: a
  cast (a bit cast, an integer made a pointer) to a pointer to another
  type than the object's, a record that holds it, or void; a cast of a
  value that may point to a slot holding a pointer to it (the slot of
  `__builtin_bit_cast`) to a pointer to a pointer of another type; a
  union's member read as another pointer type than the one stored; a
  `memcpy` of a pointer to it into a pointer of another type; a byte
  view of it (`char`, `unsigned char`, `std::byte`) used for anything but
  clearing, copying or freeing it whole (`memset`, `memcpy`, `memmove`,
  `free`, `operator delete`, a comparison, a lifetime marker); a pointer
  to one of its members. A check of a value typed as the object (or as
  what holds it) applies wherever the cast is; one of a value that only
  the classes say may point to it applies in the program's own files and
  in libstdc++'s `static_pointer_cast`, `reinterpret_pointer_cast`,
  `const_pointer_cast` and `dynamic_pointer_cast`. The rest of the
  system's headers (libstdc++'s allocators and containers) are taken to
  type as their element only storage they allocated, and a cast of
  storage an allocator has just returned is no reinterpretation. A
  program breaks it by having another part of libstdc++ read the object
  as another type, which needs the program's own specialisation of a
  template in `std`, or a header of its own in a system directory.
- **The shim's runtime is the compiler's, known by its headers.** The
  functions defined in the shim's `lifted.hpp`, `queue.hpp`,
  `bounded.hpp` and `c_queue.h`, in a directory `shim` that holds
  `lifted.hpp`, and in the `runtime` directory beside it, are one class:
  what any of them is handed, any of them may hand back, and they keep it
  from everyone else. Never by a function's name: the program may name
  its functions as it likes (namespace `wtc`, `wtc_*`), and a function a
  linked file defines is never the runtime. A program breaks it only by
  placing a header of its own under one of those names in the compiler's
  shim directory.
- **The runtime's instantiations mean the program's types.** They are
  compiled in a unit of their own (the runtime's header, the file that
  defines the container's type, the instantiations); the link keeps of it
  only what the program's files do not define, runs none of its
  initialisers, and stops if it defines one of the program's types
  otherwise than the files do (a `#pragma` or a macro of the file's), in
  which case nothing lifts. Checked, not assumed.
- **No file finds the module's symbols by name at run time.** Another
  file reaches the module's symbols through the symbols nm lists for it,
  and the executable exports none it does not list: `-rdynamic`,
  `-Wl,-E`, `--export-dynamic` make the world open. A `dlopen` or `dlsym`
  of the program's own is off the list, and returns the outside's values;
  a library that looks up the executable's symbols by a string it builds
  is outside the contract.
- **A process does not fork with the queue in use.** `fork` is not on
  the list; a child that uses a queue its parent shares with other
  threads is outside the contract, for the original as for the
  substitute.
- **A library `-l` finds only in the system's directories is the
  system's.** It is taken to hold no code compiled from the class, and is
  not listed: the C library, libstdc++, the system's libjpeg or zlib are
  built without the program's headers. A library found in a `-L`
  directory (given directly, inside `-Wl,`, or in `LIBRARY_PATH`), and
  every object file, archive and shared object linked, is listed with nm
  as a file of the program's. A program breaks the assumption by
  installing a library of its own, built from the class's header, in a
  system directory and linking it with `-l` and no `-L`.
- **A lifted wait's sections, and the calls they make.** Condition (k)
  of "Lifting a wait" follows a call through a pointer to the functions
  whose address the module takes that it may legally call (calling a
  function through a pointer of an incompatible type is undefined
  behaviour; the object of a call through a pointer to member, which the
  front end passes as `void *`, fits any), and models the functions with
  no body here it allows ("Lifting a wait", (k)): the memory functions
  and pthread mutexes change nothing a predicate reads; libstdc++'s
  strings and exception classes may call the program's replacement
  allocation functions; throwing, catching and exception pointers may run
  the destructors of what the program throws. A program breaks it by
  making a write the predicate reads through one of these without such a
  call (a `memcpy` into a `std::atomic<bool>`, undefined behaviour), or
  by a libstdc++ function calling back into the program by a path the
  model omits. A member the waiting section changes is reached only by
  the module's code: its address goes only to its atomic operations, and
  code the pass does not see reaches the module only through the
  functions whose address it takes.
- **Anything the driver does not understand means open world.** An
  argument that is neither a source file, a flag (with its value, for the
  flags that take one), nor a linker input `wtc-cc` lists (`other.obj`,
  a file of no suffix), a response file, a linker script (`-T`),
  `-Xlinker`, a `-Wl,` part other than `-l`, `-L`, `-rpath`, `-soname`
  and the linker's layout flags, a library `-l` finds nowhere, and the
  executable's symbols exported: `wtc-cc` cannot tell what it links or
  who may name the program's symbols, and compiles the module as for
  `-c`, where nothing lifts. A program breaks the assumption only through
  a linker input `wtc-cc` takes for something it understands, which is a
  finding against the driver.

### Known limitations

What the pass refuses rather than models, so that a refusal of one of
these shapes is expected, not a finding:

- the object read as another type by the module itself, in every form
  the list above names (a pointer to a member, a cast, a slot, a union, a
  `memcpy`, a byte view other than whole), even where the program is
  well-defined (a standard-layout class read through its first member);
- the object reaching a function off the audited list: `mmap`, shared
  memory, `pread`, `recv`, `dlopen`/`dlsym`, signal handlers, `setjmp`,
  `qsort` and other callback interfaces, inline assembly;
- what the program prints, writes or reads, when its class may hold the
  object's address: printed values are the outside's, and under the
  field-insensitive analysis used until 30 Nov 2026 a value computed from
  a class that holds the queue could be one class with it (the points-to
  sets that replaced it keep an object's fields apart). CTPL was refused
  this way from 23 to 30 Nov 2026 (since 30 Nov the points-to sets keep
  them apart, and CTPL's library build and its model lift), its model
  (`Lifted/ctpl.cpp`, "main prints a value that may point to it") and the
  library with the leg's driver ("the global `__once_callable`, which is
  only declared here, may hold it", from `std::call_once` inside
  `std::packaged_task`). Diagnosed on 23 Nov 2026: a lambda's captures are
  one class (the worker's `[this, i, flag]` makes the thread index one
  class with the pool, the driver's `[&]` every local of `main`); a small
  function of the system's headers that calls another
  (`std::atomic<bool>`'s conversion calls its `load`) is linked once for
  all its callers, which joins every `std::atomic<bool>` the program
  reads; the container's own construction, which the rewrite replaces,
  makes the container's class point to itself; and at `-O1` and above the
  vtables the front end emits join every virtual call's targets (through
  `__cxa_pure_virtual`, in every abstract class's vtable). Following a
  closure's captures one by one and summarising such functions makes the
  model lift at `-O0`, not above; the rest needs a context-sensitive
  treatment of the system's headers, not a small change. CTPL's own wait
  lifts all the same ("Lifting a wait"): it needs the queue's operations
  atomic, which they are under the queue class's mutex as written;
- the real spdlog and g3log, refused for these causes (`verdict=` and
  `explain`, 1 Dec 2026). spdlog lifted until 23 Nov 2026 (the closed
  world was decided by types before PR #67), was refused from 23 to 30
  Nov by the unification-based escape analysis
  (`benchmarks/results/2026-11-28-lift-coverage`), and is refused since 30
  Nov, with both of its programs, by "the points-to analysis spent its
  work budget of 200000000 steps (the option work-budget) before its sets
  were complete" (`benchmarks/results/2026-11-30-points-to-budget`). With
  no budget (`benchmarks/results/2026-12-01-spdlog-box`) the benchmark's
  query takes 382 million steps as they are counted since 1 Dec 2026 (1.9
  billion of the old count on main 9e97a97) before the outside's set
  passes the bound. The
  work is in byte pointers that each point to the characters of every
  string, every fmt buffer and every log message, about 4,000 locations,
  held by some 12,000 of its nodes: fmt's and libstdc++'s functions are
  analysed once for all their callers, and each class's member functions
  once for all its objects. Lifting spdlog needs a context-sensitive
  analysis of those, not a small change. g3log, which lifted on 30 Oct
  2026 and from 31 Oct no longer built as one unity (`wtc-cc --unity`
  found a file that meant something else in it), is refused, compiled
  apart, by "(f) ... `kjellkod::Active::run`, whose address may reach code
  the pass does not see (`std::operator<<` writes a value that may point
  to it with `std::__ostream_insert`)" and "(a)
  `g3::LogWorkerImpl::bgSave` makes a value that may point to it a
  pointer to a function", and its model (`Lifted/g3log.cpp`) because
  `std::function`'s storage, a union, is one location, so its manager may
  be a function of the C++ ABI's data;
- under the field-insensitive analysis used until 30 Nov 2026, not
  measured since with the points-to sets: a class that holds the queue
  and a container of elements that point back to it is one class with
  them, and so are the objects of every
  std::function a small function of the system's headers with calls
  merges (a template accessor is not summarised);
- C: a queue in a union read through another member, a ring whose index
  is narrower than 32 bits and the slot count, a ring whose indices are
  bit-fields (the evaluator does not read `set_bitfield`), a channel of
  channels handed as `void *`;
- C++: a class in a union read through another member, as for C (since
  28 Nov 2026; until then the union rule was the C pass's alone);
- a wait (condition (l)): the object of the class, or one that holds it,
  reached as another type other than at a conversion of a pointer to it,
  a call handed such a pointer or a member step into a union: not
  checked. A pointer kept in a slot and read back as another type (a
  `void **`, `std::bit_cast` to `uintptr_t`, a union of a `Holder *` and
  a `void *`), the object built by placement new into a byte buffer (or a
  `std::variant`, which keeps it in an `__aligned_membuf`), the address of
  a holder's other member used for the whole (`fwrite(&h.tag,
  sizeof h, ...)`). The queue pass's escape analysis closes the slot and
  placement-new families for a queue; the wait pass does not run it (see
  (l) under "Lifting a wait"). `dynamic_cast<void *>` reaches the pass as
  a conversion and is refused; a `std::optional` of the class lifts, its
  empty member built with no step into it;
- several files: a static whose name another file has and that the
  file's inline assembly names (the link stops), an alias of a static the
  front end did not emit (the link stops), the runtime's unit meaning a
  type of the program's otherwise (nothing lifts);
- anything the driver does not understand (open world, nothing lifts).

A precision cost of the type filters (`PointsTo.h`): in CIR a placement
new-expression is only a conversion from `void *` to the class's pointer,
so every such conversion, a `static_cast` from `void *` included (a
type-erased callback, `std::function`'s manager), counts as a place where
an object of the class may have been made, and the filter passes what
the converted pointer may point to.

And one shape the analyses do not see, by the assumption "No address is
rebuilt from values selected by its bits": a pointer formatted through a
digit table and handed to code the pass does not see as text. The
formatters that do so include `std::to_chars` of an integer made from a
pointer, `std::format` and fmt's `{}` and `{:p}` of a pointer, and
spdlog's formatting, which is fmt's. A program whose other file, or a
library off the list, parses such text back into a pointer and writes
through it may have a queue lifted that the code it cannot see still
reaches.

## What the substitution keeps, and what it changes

Kept:

- **The bound.** A standard container is unbounded, and so is its
  substitute. A bounded ring, such as spdlog's `circular_q`, becomes a
  queue with the same capacity, exactly, and the same answer to a full
  queue: wait, decline or overrun the oldest ("The bound", below). Its
  port to the shim (`benchmarks/apps/spdlog`) changed the bound and the
  overflow policy, which is what the audit criticised; the lifted form
  does not.
- **Sleeping.** A pop that waited on a condition variable waits in
  `wtc::queue::pop_wait` with the `spin_then_park` policy: a short spin,
  then sleep; it is never turned into spinning without end. A push wakes a
  sleeper only when one is registered, where the original notified on
  every push.
- **Shutdown.** The stop flag becomes `close()`: a closable pop returns an
  element while there is one and false once the queue is closed and
  empty, as the original's "wait until not empty or stopped; if empty,
  return false" does.
- **The element's handling.** A push that moved its parameter moves it, one
  that copied copies; a pop moves the element out, and a pop that copied
  it out lifts only for a trivially copyable type, where the two are the
  same. A move-only element lifts.

- **The order the mutex gave** its operations in the whole program, those
  that pass no element among them.

Changed: the known differences listed under "The contract" above (failure,
element lifetimes, wake-ups).

## The bound

A class may bound its queue itself. spdlog's `mpmc_blocking_queue` keeps
its messages in `circular_q`, a ring over a `std::vector` that is not a
standard container; the class waits while it is full (`enqueue`), declines
and counts a discard (`enqueue_if_have_room`) or overwrites the oldest
message (`enqueue_nowait`), by the logger's overflow policy.

### Reading a ring

The pass does not know `circular_q` by name. A container that is not
standard is read as a ring (`mlir/lib/WTC/Transforms/LiftedBounded.cpp`)
when it is four unsigned 64-bit counts and one `std::vector`, and its
constructor that takes the capacity sets one count to the argument plus
one (the slots), the other three to zero and sizes the vector by the
slots. Each member function the class calls is then evaluated
symbolically, over the counts' values at entry, and compared with the
operations of a ring of that many slots, head H, tail T, overrun count O
and slots M, written as the pass canonicalises them:

| operation | what the function computes |
|---|---|
| push | the element at T assigned from the argument; T becomes (T + 1) % M; if that equals H, H becomes (H + 1) % M and O grows by one |
| front | a reference to the element at H |
| pop front | H becomes (H + 1) % M |
| empty | T == H |
| full | (T + 1) % M == H |
| size | T >= H ? T - H : M - (H - T) |
| overrun count, its reset | O; O becomes 0 |

A test of M > 0 is true, since the constructor made M the capacity plus
one. A constant is the integer its type reads, and a conversion of a
count is the identity only where it keeps every value of its type (to a
wider type); a ring that converts a count to a narrower type, or between
signed and unsigned (`static_cast<unsigned char>(tail + 1) % M`), refuses. Which count is the head, the tail or O is whichever assignment makes
every function the class calls one of these. The capacity is the
constructor's argument: the ring holds at most M - 1 elements. A function
that computes anything else, a constructor of another form, and a ring
built by its default constructor (spdlog's "disabled" queue) refuse.

### What the class does with it

| operation | the body, after the lock is taken | becomes |
|---|---|---|
| push that waits | wait until not full; push | `lifted_bounded::push_wait` |
| push that may decline | `if (!q.full()) { q.push(v); pushed = true; }`, and after the lock `if (pushed) notify; else <the class's own code>` | the critical section becomes `pushed = try_push(v)`; the notification goes, the class's code for a declined push (spdlog counts a discard) stays |
| push that overruns | the ring's push, with no test: it overwrites the oldest when full | `lifted_bounded::push_overrun` |
| pop with a time limit | `if (!cv.wait_for(lock, d, pred)) return false;` then as the blocking pop, `return true` | `lifted_bounded::pop_wait_for_<unit>`, the duration passed as it is |
| size, overrun count | `return q.size();`, `return q.overrun_counter();` | the runtime's |
| reset of the count | `q.reset_overrun_counter();` | the runtime's |

The pops are the unbounded ones'. Every push must notify the variable the
pops wait on, and every pop the variable the waiting pushes wait on. A
push that waits only for room in a class that also closes is refused:
the substitute's would give up at `close()` while the queue is full,
where the original waits on.

### What the bound guarantees

The substitute is `wtc::bounded<T>` (`shim/bounded.hpp`) over
`runtime/bounded_ring.hpp`. Its capacity is exact: the queue never holds
more than the capacity, and a push is refused (or waits, or overruns) only
when it holds exactly the capacity at a point inside the call. Not
"capacity plus the operations in flight", and not less.

The argument. Pushes and pops take tickets from two counters, tail and
head; the element of a push with ticket i is the one the pop with ticket i
returns. A push takes its ticket with a compare-and-swap of tail, made only
when tail - head, read in that order, is below the capacity; a pop takes
its ticket only when head < tail, read in that order. At the moment of a
successful compare-and-swap the other counter can only have moved in the
direction that keeps the test true (head only grows, so tail - head only
shrinks), so the step is legal for a sequential bounded queue in the state
the counters describe at that moment; a refusal is decided by the second
read, at which moment the first counter can only have moved the same way,
so the queue was full (or empty) then. Each operation therefore takes
effect at one atomic step on the counters, inside its call, and the
sequence of those steps is a run of the sequential bounded queue: the
answers are linearisable, with FIFO over all producers, not only per
producer. After its ticket, a push may wait for the pop of the previous
lap to finish moving its element out of the cell, and a pop for the push
of its ticket to finish moving its element in: waits on operations
already in progress, as a thread waits for the original's mutex.

A settled ring (the shim's `spsc_settled`, `mpsc_settled` and
`spmc_settled` tags, a ring built settled in the runtime; the default
does not, since the order costs throughput and the original's mutex
waited anyway) has a single side order its steps the other way, as the
classic two-index ring does, so that the other side never waits for it.
One producer fills its cell first and then stores tail, so every ticket a
pop can take is filled: no pop waits for a push. One consumer moves its
element out first and then stores head, so head counts finished pops and
a push admitted by tail - head finds its cell free: no push waits for a
pop. The pop then takes effect at its store of head, and until then only
the consumer can see the element, so a push refused as full meanwhile is
ordered before the pop, an order the original's mutex allows; the step is
still one store on a counter, and the argument above holds with it. What
remains is the wait of the side that is many: with many producers and one
consumer a pop still waits for the push of its ticket, with one producer
and many consumers a push for the previous lap's pop. `bounded_test
sides` holds a push in its element's constructor and a pop in its
element's assignment, on every tag, and checks who answers at once and
who waits.

A queue whose push may overrun keeps head and tail in one 64-bit word: an
overrun takes the oldest element's ticket and its own in one
compare-and-swap, so it is one step, as under the original's mutex, and
two overruns drop two elements, never three. With two words a push could
take the slot an overrun had just freed before the overrun had pushed,
and for a moment the queue would hold the capacity plus one, which a
declining push or a size would see.

The test `bounded_test exact` (`runtime/test`) holds a pop between its
ticket and its cell and checks that pushes see the room its ticket made,
which is the case a ring that decides fullness by its cells (Vyukov's
bounded queue) gets wrong: there a stalled pop makes the queue look full
to every producer, so a declining push would discard where the original
had room. `bounded_test model` checks every answer and every size against
a sequential ring.

### What a program may still see differently

- **The overrun count.** It is incremented just after the step that
  overran, so a reader can see the queue after an overrun and the count
  before it; it is exact once the pushes in flight have returned. The
  class's getter is lifted only when its value is handed back by its
  callers and nothing else (returned, through every caller, or dropped):
  approximate counts for the user, never a decision in the program. A
  class that decides on it is refused. The size is exact: the counters at
  one instant. The discard count is the class's own, incremented after a
  declined push, as before.
- **The elements' lifetimes.** The original's vector holds capacity + 1
  default-constructed elements from construction to destruction, keeps a
  popped element's moved-from remains until its slot is written again, and
  an overrun element until a later push assigns over it. The substitute
  builds no placeholders, destroys a popped element's remains in the pop
  and an overrun element in the push that overruns it. Only the element
  type's constructor and destructor can tell.
- **Large capacities.** A capacity above 2^30 ends the program when the
  queue is built; the original allocates capacity + 1 elements up front.
  (Listed with the contract's known differences above.)
- **Failure and wake-ups.** As for every lifted queue (above): a throwing
  move ends the program; one registered sleeper is woken per push, and one
  per pop on the side of the waiting pushes.

### Producers that overrun are consumers

An overrunning push takes an element out: its thread is a consumer as well
as a producer, and the dialect's `wtc.queue_push` carries `overrun` so
that the ownership analysis counts it on both sides. Where that path
cannot run, it would cost the producers their single-consumer queue for
nothing, so the pass asks first whether any call of the overrunning push
can run. A call guarded by conditions on integers whose values the pass
can resolve (`ValueSets`, `LiftedBounded.h`) through parameters, locals,
members, `std::move`/`std::forward` and reference parameters that are
only read, in a module that has `main`, never runs when every value makes
the guard false. A value is the integer its type reads: an unsigned
value is never negative, and an integral conversion is computed modulo
the width of its type, so that a comparison, signed or unsigned, is the
comparison of the integers. A member's values are the values stored into it member
by member, anywhere in the module, and that is all it can hold only while
nothing reaches an object of its record another way: the member is
unknown when an object holding the record is written whole other than
from another (value-initialised to zero), copied into as bytes or reached
through a pointer of another type (`memcpy`, `memset`, a pointer to
member), handed to a function with no body here, made from raw memory
without a constructor (`calloc`; a record with a destructor begins every
life in a constructor), initialised by a global's initialiser, or held
in a union, whose other members share its storage; and every member is
unknown when any file is linked with this one, whose code, inlined, may
reach a record with no symbol that names it. A parameter is unknown when
such a file names its function. In spdlog's reduced model
(`test/Integration/Lifted/spdlog_mpmc.cpp`) the policy is the logger's
member `overflow_policy_`, set by its constructor from the argument
`async_factory` passes through `std::make_shared`, the constant `block`;
`thread_pool::post_async_msg_` calls `enqueue_nowait` only when the policy
is `overrun_oldest`, so the pass leaves the overrun out, the queue is
built without it, and the loggers stay producers only. In the real
program, built from spdlog's headers, `std::make_shared`'s control block
also hands the logger's address out as `void *` (`_M_get_deleter`),
which the pass does not follow: since 31 Oct 2026 the member is unknown
there, the overrun stays, and the loggers count as consumers too. The remark says
which: "never runs, so its overrun is left out (...)" or "may overrun, so
its callers are consumers too (...)", with the first value it could not
resolve. A queue built without the overrun aborts if an overrunning push
reaches it anyway, rather than let a producer consume from a queue proved
to have one consumer.

## How the runtime gets into the module

`wtc::lifted<C>` is a template the program never names. `tools/wtc-cc`
runs the pass once with `rewrite=false instantiations=FILE`, which lists
`template struct wtc::lifted<C>;`, once for each container type however
many classes have it (`wtc::lifted_bounded<C>` for a ring,
`wtc::lifted_wait<P>` for a class whose wait lifts) for each class that
would lift, and, when
the list is not empty, compiles a unit of the runtime's: `lifted.hpp`,
then the file (for the container's type), then those lines. The file
itself is compiled as written, and `wtc-link` keeps of the runtime's unit
only what the program's files do not define, runs none of its
initialisers, and stops if the unit means one of the program's types
otherwise than the files do (a `#pragma` or a macro of the file's), in
which case `wtc-cc` builds the program as written and says so. Where the
unit does not compile, each line is tried alone: a type the runtime cannot
be built for costs its own queue the lifting, with the compiler's reason,
and the others lift. `, false` in a line says that no class copies the
element when it pushes; the copying push is then not made, nor, for a type
that needs it, the copying functions kept for the compiler
(`wtc::never_copied`): a struct with a `std::vector<std::unique_ptr<T>>`
says it can be copied, and does not compile when it is. The functions of `wtc::lifted<C>` carry
both the shim's annotations (`wtc_queue_push`, `wtc_queue_try_pop_into`,
`wtc_queue_construction`) and their own (`wtc_lifted_*`), by which the pass
finds them; the `wtc::queue` calls inside them are their implementation and
are not raised to the dialect again (`insideLiftedRuntime`, `Utils.h`). A
container type that cannot be spelled at the end of the file (a lambda's,
one in an anonymous namespace) is refused. Without `--lift` the program is
built as written.

## Six real queue classes

Reduced single-file models of each, with the program's thread structure,
are the tests under `test/Integration/Lifted/`; each states what was
reduced. Read as written, without source edits (29 Oct 2026):

| program, class | verdict | why |
|---|---|---|
| CTPL, `detail::Queue` (`ctpl_stl.h`) | lifts since 30 Nov 2026 (refused from 23 Nov, lifted before); the pool's wait lifts | from 23 to 30 Nov 2026 a false refusal of the unification-based escape analysis ("Known limitations"): the pool was one class with the tasks and what main prints; the points-to sets keep them apart. Its operations match: push and try-pop, and the element, a pointer, is copied out, which is moving it. The pool's own condition variable and mutex, which serve only the workers' wait for "a task or stop", are lifted apart since 23 Nov 2026 ("Lifting a wait"), in the model and in the library with the leg's driver. The model's topology is many to many (two threads submit; the pool's workers and the stopping thread pop), so the general-purpose queue. The real library with the leg's driver (`benchmarks/apps/ctpl`), one submitter, is spmc: the workers and the stopping thread pop |
| g3log, `shared_queue` (`shared_queue.hpp`) | the model is refused since 30 Nov 2026 (`std::function`'s storage, a union, is one location, so its manager may be the C++ ABI's), and lifted before; the real program lifted on 30 Oct 2026 and is refused since 23 Nov 2026 | push and a blocking pop; shutdown is a message, so no stop flag. In the model, with one `Active` object, the queue is proved many producers to one consumer and becomes the single-consumer queue; the model runs correctly under ThreadSanitizer and `WTC_CHECK`. The real program (`benchmarks/apps/g3log`, the logger and its performance test as one unit) builds one `Active` per sink type and one for the worker, each popped by its own thread; the queue stands for all of them, so many to many (30 Oct 2026, when it lifted) |
| BS::thread_pool, `tasks` (`BS_thread_pool.hpp`) | refused | (c) the mutex also guards the running count, the waiting flag, the thread count and the stop flag; (a) the worker pops through `pop_task()`, which takes no lock itself and runs only under the mutex the worker holds, but is none of the operations; (d) `get_tasks_queued()` reads `size()`, and `wait()` sleeps until the queue is empty and nothing runs, a joint invariant of the queue and the pool |
| Bitcoin, `CCheckQueue::queue` (`checkqueue.h`) | refused | (e) a `std::vector` taken from the back, with range insert and erase; (d) the batch size is computed from `size()`; (c) the mutex also guards the idle, total and unfinished counts and the result |
| cpp-httplib, `ThreadPool::jobs_` (`httplib.h`) | refused | (c) the mutex also guards the idle count, the admission bound and the dynamic threads; (d) `enqueue` decides on `jobs_.size()`; dynamic workers wait with a time-out. Its shutdown flag alone would have been supported |
| spdlog, `mpmc_blocking_queue::q_` (`mpmc_blocking_q.h`) | the model lifts; the real program refused since 23 Nov 2026 (since 30 Nov because the points-to analysis spends its work budget on it), lifted before | `circular_q` is read as a ring of capacity `max_items`; `enqueue` waits for room, `enqueue_if_have_room` may decline (its discard count stays the class's), `enqueue_nowait` overruns, `dequeue` is the blocking pop (`dequeue_for`, used by spdlog before 1.10, the pop with a time limit). The overrun cannot run in the model, whose loggers are built with `block`, so it is left out there, and the model's queue is chosen when the pool builds it: single-consumer with one worker, else general-purpose (below). The real program, `benchmarks/apps/spdlog/bench.cpp` over spdlog's own headers, lifted until 23 Nov 2026 and ran correctly with `WTC_CHECK` and under ThreadSanitizer; since 31 Oct 2026 its overrun is kept (the policy is read through `std::make_shared`'s control block, which the pass does not follow), so its loggers were consumers too and its queue general-purpose |

So two of the six lift as models (spdlog's and CTPL's), and a third
(g3log's) matches but is refused for want of precision. Of the real
programs, read from their own sources, CTPL's lifts since 30 Nov 2026
(from 23 to 30 Nov all three were false refusals of the unification-based
escape analysis); spdlog's is refused because the points-to analysis
spends its work budget on it, and g3log's for the causes its remarks give
("Known limitations").

spdlog's queue is many producers and many consumers, because the number
of workers is known only when the pool is built; the pool knows it
before it builds its queue object, whose constructor builds the queue.
Since 30 Oct 2026 the model's tag is chosen there, as the port's is ("Reading
the threads of real programs", below): the workers' pops are followed
up through the queue object to the pool, and the queue object's
constructor is called with the tag the pool's count selects.

Bitcoin's `CCheckQueue` is not a FIFO queue to lift: its workers take
batches from the back, and the result does not depend on the order in
which checks run ("first failure wins"). It is a candidate for the work on
relaxing order (a bag of tasks rather than a queue), not for this pass,
and stays refused here.
What the three refused need is not more pattern matching but semantics
the substitutes do not have: a lock split from the program's other state
(BS, httplib, Bitcoin), a count (all three), LIFO batches (Bitcoin).

## Reading the threads of real programs

A lifted queue is only as good as the topology the analysis reads for
it, and the real programs hid their threads where the reduced models did
not. Four changes (30 Oct 2026) let the lifted programs get the verdicts
their hand ports get; each keeps the analysis's rule that a doubt counts
many, and each has a test of the shapes that must stay many.

- **A call of an alias is a call of its aliasee.** A constructor defined
  out of line is called through the front end's alias of it, which has
  no body; the call handed the object to code the analysis cannot see,
  and every queue of its type escaped (g3log's worker). Any use of an
  alias other than a call still takes the aliasee's address, and a weak
  alias, which the link may replace, is not followed: a call of it is a
  call of a function with no body here
  (`test/Transforms/QueueOwnershipAnalysis/constructor-alias.cpp`).
- **Recursion poisons only what it may rebind.** The walk follows a
  recursive function's first recurrence and no deeper, so an access
  whose queue the recursion's own parameters choose may name, deeper
  down, a queue it never saw: that access stays unresolvable and its
  type unknown. One whose queue is fixed below the recursion -- a
  global, handed through functions outside the cycle -- names the same
  queue at every depth, on the same thread, and is counted (ferret's
  loader; `recursion-poisons-one-type.cpp`).
- **Threads started from descriptors.** A function stored only into a
  field that only ever reaches a spawn as its entry, in a record the
  module keeps to itself, runs only as such a thread: it is no address
  taken, and the spawn reads the field back from the descriptors the
  call hands it (ferret's `tpool_create`). A field also called directly,
  a descriptor handed to code with no body here, or one array holding
  two entries keeps every candidate (`pool-descriptors.c`).
- **The run-time choice one call away.** decisions/0005 reads a counted
  loop's bound where the queue is built, in the same function. The loop
  may now be one call down, its bound a parameter the call passes a
  variable for (the pool's create function), and the queue's
  constructor one call down (spdlog's queue object), in which case that
  function is copied with the tag as a parameter for the one call the
  loop's function makes. A loop that may stop early is counted, since it
  starts at most one thread an iteration. Another object's queue, two
  calls of the builder, a constructor that runs more than once (the
  loop's function called twice builds the queue again under the first
  run's threads), two pools feeding one side, a bound changed before
  the loop or after the queue is built leave the static verdict
  (`loop-nested-member.cpp`, `pool-descriptors.c`,
  `Specialize/run-time-count-refused.cpp`,
  `run_time_count_rebuilt.cpp`).

## Blocking forms

The blocking pop and the close are `wtc::queue`'s `pop_wait` and `close()`
(`runtime/waiter.hpp`; the waiting pop is the dialect's `queue_pop` marked
as waiting, so the progress check sees it). `wtc::lifted<C>::pop_wait`
carries the waiting pop's annotation itself, and the queue is built with
the `spin_then_park` policy: a waiter spins briefly and then sleeps, which
measured on the pools is never slower than parking at once and matches
spinning where the gaps between tasks are short, and still sleeps, as the
original did. A class that closes must not also have a pop that waits only
for an element: once the queue is closed and empty that pop would return,
where the original waits on, so it is refused.

## Lifting a wait

A thread pool keeps its tasks in a queue and puts its workers to sleep on
a condition variable of its own, under a mutex of its own, with a
predicate that pops the queue or reads a stop flag. CTPL's worker:

```cpp
std::unique_lock<std::mutex> lock(this->mutex);
++this->nWaiting;
this->cv.wait(lock, [this, &_f, &isPop, &_flag](){ isPop = this->q.pop(_f); return isPop || this->isDone || _flag; });
--this->nWaiting;
```

and every push notifies under that mutex (`q.push(_f); std::unique_lock
lock(this->mutex); this->cv.notify_one();`). Lifting the queue class
replaces the queue and keeps this wait: the worker still takes the pool's
mutex, and a push still wakes a sleeper through the condition variable, a
futex wake of a few microseconds that the pushing thread pays. Probe Q5
(23 Nov 2026) measured CTPL with the wait replaced by hand with the
runtime's eventcount (`runtime/waiter.hpp`): 1.5-2.6x with one submitter,
4-10x with four. Since 23 Nov 2026 `--wtc-lift-locked-queues`
(`mlir/lib/WTC/Transforms/LiftWaits.cpp`) makes that replacement itself,
opt-in with `--lift` as the rest of lifting.

### What it becomes

The class keeps its layout. The condition variable's storage holds a
pointer to an eventcount, `wtc::lifted_wait<P>` (`shim/lifted.hpp`):

| in the program | becomes |
|---|---|
| the condition variable's construction and destruction | `construct`, which also chooses the wait's policy (below), and `destroy` |
| `cv.wait(lock, pred)` | std::condition_variable::wait's own loop, `while (!pred()) wait(lock);`, copied into a function of the module's with its sleep replaced by the eventcount's `step`, between `begin` and `end` |
| the wait's `std::unique_lock` on the mutex | built without taking the mutex (`std::defer_lock`): the waiting thread no longer takes it, and the lock's destructor finds nothing to unlock |
| `cv.notify_one()`, `cv.notify_all()` | the eventcount's: a fence and a read, and a futex wake only when a waiter sleeps (one, or all) |
| every other section of the mutex | unchanged: it still takes the mutex |

The predicate is looked at, as before, until it is true; the eventcount
announces the waiter before its last look and sleeps only while nothing
has been published since (the protocol, and the two fences that rule out
a lost wake-up, are `runtime/waiter.hpp`'s). Copying the library's loop
rather than writing one keeps the predicate's call where the analyses
see it: the topology of the queue it pops is read through it as before.
A predicate's closure of up to 16 bytes (`[this]`, `[this, &x]`) is passed
in registers, as one or two `void *` loaded from a copy of it; the pass
reads the copy back to the closure the waiting function builds.

### The conditions

As for a queue, every doubt refuses and the remark names the condition
("locked wait cv in P not lifted: (k) ..."):

- **(g) A closed module.** It has `main`, nothing is linked with it and it
  is not compiled to be linked later (`-c`), and every member function of
  the class has its body here. The rule is the queue's (f) without the
  escape analysis: with nothing linked, the code the pass does not see is
  the system's libraries, and they touch a program's condition variable
  only when handed it, which (h) refuses. Code of another file, which
  could notify or wait on it as written, is excluded outright.
- **(h) The condition variable serves one wait.** It is constructed,
  destroyed, notified (`notify_one`, `notify_all`) and waited on, with a
  predicate, at exactly one place, and its address goes nowhere else.
  Refused: a wait without a predicate (a loop of the program's own around
  `wait(lock)`), a timed wait (`wait_for`, `wait_until`), a second wait
  (on another predicate, which a notification meant for the first would
  also wake), the variable handed to anything
  (`std::notify_all_at_thread_exit`), and a body of
  `std::condition_variable::wait<Pred>` other than the loop above.
- **(i) The mutex serves locks.** It is constructed and taken only by
  `std::unique_lock` and `std::lock_guard` objects, each used only to be
  built and destroyed, so that its section is its scope: `unlock()`,
  `release()` (which keeps the mutex locked past the scope) or `mutex()`
  refuses. The wait's lock is a `std::unique_lock` built on it in the
  waiting function, used besides only to wait with.
- **(j) The predicate needs no mutex.** It reads only a queue whose
  operations are each atomic on their own, by its try-pop (a queue class
  the pass read, refused if at all only for the closed world of its
  storage: as written its operations are atomic under its own mutex,
  lifted they are the runtime's), `std::atomic<bool>` flags by their loads
  (members of the class or reached through its captures), its captures,
  and the waiting function's locals it captures by reference; it writes
  only those locals, whose address goes nowhere but the predicate, the
  waiting function's loads and stores, and the queue's operations.
  Anything else it reads, a plain member, a global, a function it calls,
  refuses: without the mutex the read could race.
- **(k) The sections.** The wait's section runs without the mutex once
  lifted: the waiters run theirs at the same time, and the other sections
  no longer exclude it. It reads and writes only the waiting function's
  locals (a global, a static, a member, refuses: another section may be
  writing it), and changes the class's state by at most one atomic
  read-modify-write on each side of the wait, its result unused, of a
  member the predicate does not read (CTPL's `++nWaiting` and
  `--nWaiting`): the original's mutex made each side one step, and a load
  and a store, or two read-modify-writes, would no longer be one. The
  address of such a member goes only to its atomic operations, and
  nothing outside the wait's section touches it, at any depth of the
  calls made, in a section of the mutex or in a function that notifies
  (a notification decided on a count of the waiters, read under the
  mutex, could miss a waiter that counts itself and looks without it).
  Every other section of the mutex keeps it and must change nothing the
  predicate reads, at any depth of the calls it makes: no call of the
  queue class's functions, no write of a `std::atomic<bool>`, no call of
  a function with no body here that the pass does not model (below).
  Otherwise the predicate, read without the mutex, could see such a
  section half done (a task pushed and the stop flag not yet set, or the
  reverse), which the original's mutex never shows it.
- **(l) The object stays whole.** No object of the class is copied whole
  or as bytes, no pointer to it is converted to another type, and no
  pointer to one of its members is formed: a copy of the lifted condition
  variable is a copy of a pointer to its waiter. Since 28 Nov 2026 the
  same holds for an object that holds one by value, at any depth: no
  pointer to the object or to such a holder is converted to a pointer to
  a type that does not hold the class (but for one given only to `free`
  or `operator delete`, which gives the storage back), or handed to a
  function with no body here, directly or through a pointer that may
  reach one, and a union that holds the class is not read through
  another member. With nothing linked (g), the code with no body here is
  the system's libraries. The rule sees the conversion, the call and the
  member step, not what a pointer becomes after them; the shapes it
  misses are under "Known limitations". The queue's (f) asks the
  points-to sets (`PointsTo.h`), which follow the values and keep an
  object's fields apart; until 30 Nov 2026 a field-insensitive analysis
  put a pool in one class with whatever its workers' captures reached,
  and refused every pool whose program printed a count, CTPL's among
  them.

Calls through a pointer, in (k), reach every function whose address the
module takes (a vtable's entry, a function made a pointer, a pointer to a
member function) that the call may legally call: as many parameters as it
has arguments, or no more for a variadic function, each the argument's
type, or for a pointer to a class, a pointer to a class derived from it
(whose overrider a virtual call reaches), or any pointer for an argument
the front end passes as `void *`, as it passes the object of a call
through a pointer to member (`(o.*f)()`, and so `std::invoke`,
`std::mem_fn`, `std::bind` over one). One of no such function reaches code
the pass does not see: refused, unless its object is of a class of
libstdc++'s, whose overriders are libstdc++'s.

A function with no body here is what its model says, and anything else
refuses: the memory functions and the pthread mutex and condition
variable functions change nothing the predicate reads; libstdc++'s
out-of-line string and exception class members allocate, and so may call
the program's replacement of `operator new` or `operator delete`, which
the pass then follows; throwing, catching, rethrowing and dropping an
exception pointer's last reference (`__cxa_throw`, `__cxa_end_catch`,
`std::rethrow_exception`, `std::exception_ptr`'s members, the futures'
result base, the `std::__throw_*` helpers) may in addition run the
destructor of anything the program throws, which the pass names from
every `__cxa_throw` and `std::make_exception_ptr` and follows. With a
terminate, unexpected or new handler of the program's installed, these
refuse. CTPL's push holds the mutex while it returns `pck->get_future()`,
whose exception paths release shared states through virtual calls; they
reach only such functions, and nothing CTPL throws.

### What the substitution keeps, and what it changes

Kept: every run of the lifted wait returns where the original's would,
with its predicate true, having looked at it under the same conditions.
The original allows spurious wake-ups, so the number of times the
predicate is looked at is not something a program can rely on; a
predicate's look that finds nothing changes nothing (a failed try-pop, a
flag read). A change the predicate reads, made before a notification,
is seen by the waiter's next look or wakes it, as the original's mutex
and notification guarantee: the queue's push, or the stop flag's store,
is sequenced before the eventcount's fence in the notify, and the
waiter's look after the fence of its announcement.

Kept on x86-64: the order of the waiting section against the sections that
still take the mutex ("The order the mutex gave", above).

Changed, outside the contract:

- **The sections overlap.** The waiting thread takes the mutex no longer, so
  its section and another run at the same time. Plain members read or
  written in the wait's section, which would race, are refused by (k).
- **Wake-ups.** A notification wakes a sleeper only when one is
  registered; a waiter may spin before it sleeps (the policy, below).
  Only timing tells, and the CPU time and context switches the process
  uses.
- **A predicate that throws** leaves its thread counted among the
  eventcount's waiters, which costs later notifications a wake-up and
  loses nothing.

### The policy

The eventcount spins (pause, then yield between looks), parks at once, or
spins for 4 us and then parks (`spin_then_park`, the default of every
lifted queue). Probe Q5 measured the three on CTPL, BS::thread_pool and
spdlog (62 cells, 20 cores of a-p13) and found one rule per queue end that
beats the default by a geometric mean of 1.22 with at most +1.4 cores:

> spin if the other end has exactly one thread and this end at most four
> waiters, or if the threads of both ends outnumber the processors of
> the affinity mask; otherwise spin, then park after 4 us.

The lifted wait keeps the first half of that rule and not the second:

> spin if the other end has exactly one thread, this end at most four
> waiters, and the threads of both ends fit the processors of the
> affinity mask; otherwise spin, then park after 4 us.

Spinning in Q5 never parked, which an idle pool pays for with a core per
waiter for as long as it is idle. The lifted wait's spin is bounded: it
pauses for 4 us, then yields between looks until 64 us since the wait
began are spent, then parks. Q5's cells say what the bound costs: where
the rule spins, spin_then_park with a 64 us pause kept 0.98 of
spinning's rate (geometric mean of 19 cells, 0.90 at worst). A timed leg
on focs (CTPL, 24 Nov 2026, `benchmarks/results/2026-11-24-d5-wait`)
puts the lifted wait at 1.28 to 1.51 times the original with one
submitter and 2 to 16 workers, and at 1.02 to 1.66 times with four
submitters.

Where the threads outnumber the processors the wait first spun too,
pausing, then yielding for 16 ms before it parked. That budget came from
one untimed cell on a-p13 (4 processors, one submitter, eight workers),
where 16 ms reached spinning without end and shorter budgets did not. It
did not hold. The timed leg swept the budget from 64 us to 64 ms on 4
and 8 processors: throughput fell as the budget grew, 16 ms reached 0.48
to 1.21 of the original and 0.36 to 0.93 of parking after the pause, and
parking after the pause was the best policy in four cells of five. On
that host a yielding waiter does not give its processor to the thread
with work often enough to pay for the yields, and spinning without end
loses as well. The oversubscribed branch now parks after the 4 us pause.
Measured again with it (`2026-11-24-d5-wait-releg`), the lifted wait is
1.18 to 1.72 times the original there and 1.7 to 3.1 times the 16 ms
build from eight workers on, with round trips of one task in flight 2.3
times shorter.

Parking at once, with no pause, was measured in the same re-leg, since a
probe of unlifted queues had seen it ahead of the rule untimed. It wins
every cell whose queue is never empty: 1.06 to 1.37 times the pause, on
fewer cores. It loses the cells with one task in flight, where every
round trip pays a futex wake, by 1.5 to 2.6 times. Which of the two a
program is depends on its load, which the pass does not see, so the
policy keeps the pause.

The pass reads the counts from the thread walk (`ThreadInstances.h`) and
hands them to `construct`, which applies the rule when the class is built
(`wtc::lifted_wait_policy`, `shim/lifted.hpp`):

- **producers**: the threads that call the popped queue class's pushes,
  when each is one thread; otherwise not known;
- **waiters**: the threads that reach the wait, when each is one thread;
  or, when they are started by one loop (the spawn in it, or up to three
  calls below it, as CTPL's `resize()` starts `set_thread()`), the bound
  of that loop (`i < n`), when the function that builds the class passes
  it from a parameter it keeps and calls the loop's function once: that
  parameter is read when the condition variable is built (CTPL: the
  pool's size, given to its constructor);
- **paced**: a producer whose push, on every iteration of its loop, comes
  after a call that sleeps, reads or waits (a sleep, `read`, `recv`,
  `poll`, a condition variable's or a future's wait, a join), outside any
  branch of the loop. Q5 found spinning pure waste there (+0.8 to +7.6
  cores for an unchanged rate).

With either count not known, or a producer paced, the policy is
`spin_then_park` with its 4 us pause, as before, whatever the mask: the
oversubscribed branch counts only known threads. With both known it is
the rule's, and the affinity mask is read then, once
(`sched_getaffinity`); `runtime/test/lifted_policy_test.cpp` checks the
rule on masks it sets. The counts choose
only the policy: every policy is a complete wait over the same predicate,
so a count the walk gets wrong (it may count one `std::thread` twice)
costs time, not faithfulness. The remark says what was read: "1
producers, waiters read when it is built".

Assumptions of the policy, which only performance depends on:

- **A time-sharing scheduler.** Spinning relies on `sched_yield` giving
  the processor to the thread waited for. Under `SCHED_FIFO` or
  `SCHED_RR` a spinning thread of higher priority never lets a
  lower-priority producer on the same processor run, which is a livelock,
  worst where the threads outnumber the processors, a case that now
  parks. `construct` reads the building thread's policy and never spins
  under a real-time one; a
  thread that changes its policy later, or a program run under `chrt`
  after the class is built, is not seen.
- **No CPU quota.** Under a cgroup's CPU quota a spinner spends the
  quota; the rule does not read it.
- **The affinity mask at construction.** It may change later; the policy
  stays.
- **Producers not paced in ways the pass does not see** (a producer that
  waits for input through a function of its own the walk does not
  enter): a spinning waiter then burns up to a core while it waits.

## C queues

C programs write the same queue as a struct and a handful of functions
over it. PARSEC's ferret (`src/queue.c`) and dedup (`queue.c`, `queue.h`)
keep a ring of pointers, a pthread mutex, two condition variables and a
count of the producers that have finished:

```c
struct queue { int head, tail; void **data; int size;   /* ferret */
               int prod_threads, end_count;
               pthread_mutex_t mutex; pthread_cond_t empty, full; };
int dequeue(struct queue *q, void **to) {
    pthread_mutex_lock(&q->mutex);
    while (q->tail == q->head && q->end_count < q->prod_threads)
        pthread_cond_wait(&q->empty, &q->mutex);
    if (q->tail == q->head && q->end_count == q->prod_threads) {
        pthread_cond_broadcast(&q->empty); pthread_mutex_unlock(&q->mutex); return -1;
    }
    *to = q->data[q->tail];
    if (++q->tail == q->size) q->tail = 0;
    pthread_cond_signal(&q->full); pthread_mutex_unlock(&q->mutex); return 0;
}
```

`--wtc-lift-c-queues` (`mlir/lib/WTC/Transforms/LiftCQueues.cpp`) lifts
them into the runtime of `shim/c_queue.h`, built on the same bounded ring
as the lifted C++ classes, so that the ownership analysis and the
specialisation apply to programs never ported.

### Reading the functions

A candidate is a struct with a `pthread_mutex_t` and a `pthread_cond_t`
member, and its functions are every function that takes a pointer to it.
There are no member functions to go by, and the ring's operations may be
helpers of the program's (dedup's `ringbuffer_*`, static inline in a
header) that the threads also use on rings of their own; so the pass reads
each function by evaluating its body symbolically along every path,
calling into the helpers it calls, with the struct's members as symbols:
the value a member had when the lock was taken, and, after a wait, a fresh
value, since another thread held the mutex in between. Arithmetic on the
indices is put in one form, so that `if (++i == n) i = 0`, `if (i + 1 >=
n) i = 0` and `(i + 1) % n` are one increment, and `h == (t - 1 + n) % n`
and `(h + 1) % n == t` one test of fullness, given that the indices stay
below the slot count, as every function keeps them. Two paths that differ
only in which way an `if` went and in the values it chose are merged. A
branch that ends the program (an assertion, `abort`, `exit`) is a check
the substitute does not make, and refuses the struct (condition (d)
below), with one exception: init's check of its own allocation.

What a path decides on is read as a truth table over four facts: the ring
is empty, it is full, the end count has reached the producers, the batch
moved something. So the predicates may be written either way round, and
`while (empty && !ended)` followed by `if (empty && ended)` is the pop
whose second test can only mean "finished".

Each function is then one of:

| operation | the body | becomes |
|---|---|---|
| init | the mutex and variables initialised; `data = malloc(sizeof(void *) * S)`; the slot count `S`, a parameter plus a constant; both indices and the end count zero; the number of producers from a parameter; nothing returned, or a constant | `wtc_c_queue_init(q, tag, S - 1, producers, ends)`, at every call of it, the constant in place of the call's value |
| destroy | the mutex and variables destroyed, the ring freed; nothing returned, or a constant | `wtc_c_queue_destroy` |
| push | wait while full; store at one index, advance it by one modulo `S`; wake the pops | `wtc_c_queue_push_wait` |
| pop | wait while empty and not finished; if empty, return a constant; else take at the other index, advance it, wake the pushes, return another constant | `wtc_c_queue_pop_wait`, its answer mapped to the two constants |
| terminate | the end count incremented; the pops woken, at least when it reaches the producers; nothing returned, or a constant | `wtc_c_queue_terminate`: the counted close |
| batched push | wait while full; move elements from the caller's ring while it is not empty, the queue not full and fewer than the limit have moved; wake the pops if any moved; return how many | `wtc_c_queue_push_batch` |
| batched pop | wait while empty and not finished; return a constant if finished; move elements into the caller's ring as above; wake the pushes if any moved; return how many | `wtc_c_queue_pop_batch` |
| helper | reads members and returns a value (dedup's `queue_isTerminated`), called only by the above | left in place, unused |

The construction is moved to the call sites of init, so that every queue
has a construction of its own, whose tag the specialisation pass chooses
for that queue; init itself is called by nothing else (its address must
not be taken). The runtime's entry points take the queue as `void *`; each
struct calls them through functions of its own, `wtc_c_queue_*.<struct>`,
which take a pointer to the struct and carry the annotations the lifting
pass raises, so that a queue's type, which the ownership analysis reads
from the pointer its operations are handed, is the struct.

### The proof

As for the C++ classes, every doubt refuses, and the remark names the
condition:

- **(a) Confinement.** The module has `main` and no file linked with it
  names the struct's functions or its objects (`named-elsewhere`, as for
  the ownership analysis; with `-c`, other units may touch the struct, so
  nothing lifts). Outside its functions the program only passes pointers
  to the struct to them, compares and frees them, and stores them in a
  local or a global of the pointer's own type (or an array of them) whose
  address goes only to loads and stores: a member touched elsewhere, a
  struct copied, a pointer handed to anything else or stored anywhere
  else (a member of another struct, which other code may read) refuses.
  A global struct initialised statically (`= { ... }`), which init never
  builds, refuses. A struct or array that holds the queue (`struct app {
  int id; struct chan q; }`) is confined as the queue is, since what
  reaches it reaches the queue: it is not copied or written whole, a
  pointer to one is only stepped into, compared, loaded and stored as its
  own type, handed to functions with a body here and freed, and one
  initialised statically must leave the queue inside it zero. A union
  that holds the queue is read only through the member that holds it:
  its other members share the queue's storage. No queue may be reached
  by code the pass does not see, a file linked or not, nor read by the
  module as another type (offsetof arithmetic from another member of a
  struct that holds it): the escape analysis of condition (f), with the
  struct's functions as the operations, decides it. Each function is one of the operations or a helper
  only they call. What init, destroy and terminate return must be a
  constant, which the substitute returns in its place; a value computed
  from the queue or from the allocation refuses.
- **(b) The mutex is held** from the first touch of the struct to the last,
  on every path, in every operation; init and destroy take no lock. A
  wait is given the mutex held.
- **(c) The mutex guards the queue and nothing else**: an operation writes
  only the index it moves, or the end count, and outside the queue
  nothing but the element a pop hands to its caller (`*out =
  q->data[q->tail]`) on the path that takes one: a pop that also clears
  `*out` when the queue is finished, reports through another parameter,
  or an operation that counts in memory of the caller's, refuses, as do
  init and destroy writing outside the struct, and an operation that
  wakes a condition variable outside it. A batch's ring is the caller's
  own, and so is where a pop puts the element ("Where a pop puts the
  element", above). For the ring, at every call it is the address of a local of the calling function that
  goes to nothing but direct calls (not to a thread), so no other thread
  can reach it while the substitute fills it without a lock; the batch
  writes nothing of it but its two indices, and those only in the loop.
  The batch's limit is compared with the count as written: converted on
  the way into a type that does not hold all of its values (`(int)max` of
  a `size_t`), it refuses.
- **(d) Waits the substitute keeps.** A push waits while the ring is full,
  a pop while it is empty and producers remain (or while it is empty, for a
  struct with no end count), each in a loop around `pthread_cond_wait`;
  the push wakes the variable the pops wait on, the pop the one the pushes
  wait on, the termination that reaches the producers every pop
  (`pthread_cond_broadcast`), as the substitute's counted close does: one
  that signals wakes one, and the others would sleep on where the
  substitute wakes them. A timed
  wait, a pop that gives up before every producer has finished, a push
  that writes over a full ring refuse. So does a branch on which an
  operation ends the program, whatever it reads (dedup's assertions that
  nothing is pushed after the queue has finished and that no element is
  null, a check of a parameter): the substitute does not make the check.
  The one allowed is init's on its allocation (dedup's
  `assert(!ringbuffer_init(...))`), which the substitute's own allocation
  makes as well: it ends the program when it fails. The number of
  producers is one the substitute's `int` holds, kept in the struct with
  its value, and compared with an end count of 32 bits or more, signed if
  it is: an `unsigned` or a `size_t`, whose largest value may mean a queue
  that never finishes, refuses. A program that may cancel a thread
  refuses, as for C++.
- **(e) FIFO.** Elements go in at one index and leave at the other, each
  advanced by one modulo the slot count that init set with the
  allocation (an index wrapped at a constant of its own refuses). Each
  index holds every slot: it holds every value of the slot count's type,
  or has 32 bits or more (the substitute ends the program at init above
  2^30 slots); a narrower one (`unsigned char` under an `int` count)
  would wrap at its own width first, and refuses. The slot count is kept
  in the struct whole, or in 32 bits or more: 300 slots in an `unsigned
  char` are 44. The ring
  holds pointers: a ring of `long` or `double`, of a pointer's size, is
  refused.

### What the substitution keeps, and what it changes

The capacity is the ring's, exactly: `S - 1`, the slots the original's
test of fullness lets it fill (`runtime/bounded_ring.hpp`). A ring of no
slots (S = 0, as a count read at run time may be) is built with no room:
its pops answer as the original's empty ring does, and a push, which in
the original writes outside an allocation of no bytes, waits. A slot
count below zero ends the program at init, where the original allocates
a size that wraps (listed with the changes below). A waiting
thread spins briefly and then sleeps. The pop answers "finished" once the
queue is empty and as many terminations as init was told have happened;
elements pushed before the last termination are still popped. What a
termination beyond the producers does depends on how the program tests
its end count. Where every test is `<` or `>=` (`end_count >=
prod_threads`), it changes nothing, in the original and in the
substitute. Where one tests equality (ferret's `end_count ==
prod_threads`), the original goes wrong after it, its pop taking from an
empty ring or waiting for ever, and the substitute ends the program
instead, a documented change.

A batch's limit is the program's value, every value of its type: a
`size_t` of -1 is no limit, an `int` below zero moves nothing. A batch
with nothing to move (an empty ring of the caller's, a limit of zero)
only waits, as the original does; a wake-up it takes is passed on, so
that a thread with something to move, which the original's broadcast
would wake, is not left asleep.

The original's operations are done with the queue when they release the
mutex, so a thread that has seen an operation's effect (the queue
finished, its element) may destroy the queue at once, before joining the
thread that made it. The substitute's operations wake sleepers after their
effect is visible; destroy waits until no operation is still in the
runtime, and frees the queue then.

A batch is taken or appended at one step, and so are its size and its
place in the queue. The ring's head and tail, the counts of pops and
pushes taken, are the two halves of one word, and a batch (`try_push_n`,
`consume_n`) reads the word, takes k as the least of what it asks for and
what the queue allows (the elements there, or the room), and moves its
counter by k with one compare-and-swap of the word, which fails, and the
batch looks again, if either counter moved since the read. So the k
tickets are adjacent, the batch's elements are the adjacent run at the
head (or at the tail) at that step, and k is what the original would
have moved under its mutex at that step. Two consumers' batches are then
disjoint runs of the queue, each the run at the head at its own step:
the batched pop is lifted whatever the number of consumers, as the
batched push is whatever the number of producers. A batch reads a cell
only after its push has filled it, as a single pop does.

Both counters must be in the one word. With two words, as the ring keeps
them for the C++ classes' single pushes and pops, a batched pop would
read tail, take k by it and move head later, and a batched push between
the two would still see the old head: each sees the queue before the
other. With two elements queued in a queue of four, a pop and a push
both asking for ten would take two and append two, where the original
gives two and four or four and two (`c_queue_test crossing` holds one
batch at that point and runs the other). A single push or pop does not
need it: what it decides is only whether the queue is full or empty, and
the other counter can only have moved the way that keeps the answer
true ("What the bound guarantees", above). A queue lifted from C keeps
every operation on the one word.

The order the mutex gave the operations in the whole program is kept ("The
order the mutex gave", above).

Changed: failure on
allocation ends the program (init's own check of it, the one assertion
allowed in the struct's functions, ends it too); a push wakes one sleeper
when one is registered rather than signalling every time; a termination
beyond the producers of a queue whose program tests its end count for
equality ends the program, as above; a slot count below zero ends the
program at init.

### Several files

The analysis takes the whole program as one module, and PARSEC keeps
ferret's queue in its library and dedup's in a file of its own. `wtc-cc
a.c b.c ...` compiles each source file apart, to its own CIR module, and
links the modules into one (`wtc-link`, `mlir/tools/wtc-link`), as the
system linker links their objects:

- a symbol of internal linkage (a static function or variable, a string
  literal, what an anonymous namespace holds) is its file's own: where
  another file's symbol has its name, it is renamed (`name.uN` for the
  Nth file) in every use in its file. A header's static, or `static int
  x;` in two files, stays one object per file;
- an external symbol is one symbol for the program: its one strong
  definition is kept, or else the first of its weak or inline definitions
  (the largest of its common ones), or else one only available
  externally (an `extern template` instantiation), as the linker keeps
  one copy of an inline function or a template's instance; two strong
  definitions are an error, as they are for the linker. A file that
  declared the symbol with another type (`extern int t[];` for `int
  t[4];`) reads it through its own;
- an inline variable or a template's static member with a dynamic
  initialiser is initialised by the file whose definition is kept only:
  the front end emits each file's initialiser with no guard;
- a name a file uses and does not define is external, never another
  file's static: an alias of a static the front end did not emit stops
  the link with a reason;
- a record type is the program's where every file that defines its name
  defines it the same; a C struct tag another file defines otherwise is
  renamed for that file, with the records that hold it;
- the record layouts are merged, and the files' dynamic initialisers
  (`cir.global_ctors`, `cir.global_dtors`) run in the order of the files.

Since each file is compiled alone, it means what it means alone: its
macros, its `#pragma`s, its feature-test macros and its declarations do
not reach the other files. Until PR #67 (in main since 23 Nov 2026)
`--unity` concatenated the files into one translation unit, which had to
check that each file meant the same there and could not see every way it
did not (a header's static behind an include guard, two files' tentative
definitions of one name, "Findings of 1 Nov 2026"); `--unity` is still
accepted, changes nothing, and says so in a warning. For the lifting of
C++ classes, the explicit instantiation of the runtime for a class's
container goes after the first file in which it compiles, the file that
defines the container's type; the runtime's header goes before the file,
so that no macro of the program's reaches it. The benchmark
scripts take the original files that hold the queue, the threads and
`main` this way, and link the rest as PARSEC builds it (for ferret, its
library without `queue.o` and `tpool.o`, whose functions the module now
defines).

### ferret and dedup from PARSEC's sources

Reduced models of both queues, with the programs' thread structure, are
the tests under `test/Integration/LiftedC/`; the real programs are built
from the pinned PARSEC tree, unedited, by `benchmarks/apps/*/build.sh`
(`ferret-lifted`, `dedup-lifted`; 30 Oct 2026):

| program, struct | verdict | why |
|---|---|---|
| ferret, `struct queue` (`src/queue.c`) | lifts | init, destroy, push, pop, terminate, with ferret's capacity (`DEPTH - 1`) and the counted close over `prod_threads`. The model, which starts its threads with `pthread_create`, gets its tags when the queues are built, from the counts in `argv`, and so does the real program since 30 Oct 2026, whose stages start through PARSEC's own thread pool and whose loader reaches the first queue through a recursive directory scan: every queue spsc at one thread a stage, its producers' or consumers' side many at more ("Reading the threads of real programs", below). Before, its five queues were unknown |
| dedup, `queue_t` (`queue.c`, `queue.h`) | refused | "(d) queue_terminate ends the program when (q->nProducers < (1 + q->nTerminated)), a check the substitute does not make" (the remark of 28 Nov 2026, which also gives "(a) a queue may be reached by code the pass does not see: the global conf, which a file linked with this one names, may hold it"): its operations assert that no more producers terminate than there are, that nothing is pushed after the queue has finished and that no element is null, checks the substitute does not make. Otherwise its functions read as init, destroy, terminate, and the batched pop and push (`queue_dequeue`, `queue_enqueue`, through dedup's own `ringbuffer_*` helpers), with the counted close over `nProducers`; the model without the assertions lifts, as spsc with one thread a stage |

So of the eight queues read from real programs, C++ and C, two lift
(ferret's, and CTPL's since 30 Nov 2026), four are refused, each for a
reason the remark names (BS::thread_pool's, Bitcoin's, cpp-httplib's,
dedup's), and two that lifted before are refused: spdlog's because the
points-to analysis spends its work budget on it, g3log's for the causes
its remarks give ("Known limitations";
`benchmarks/results/2026-11-30-points-to-budget`). From 23 to 30 Nov 2026
CTPL's, g3log's and spdlog's were false refusals of the unification-based
escape analysis (`benchmarks/results/2026-11-28-lift-coverage`).

The runs below are of 30 Oct 2026, when dedup's assertions were dropped
with the replaced bodies and dedup lifted; it is refused since. Both
lifted programs computed what PARSEC's own builds compute: ferret's
output on simlarge byte for byte with one thread a stage and line for
line with four; dedup's archive of the Fedora disc byte for byte at one
and four threads. ferret lifted ran five times each with one and four
threads a stage under `WTC_CHECK` and under ThreadSanitizer on simdev;
every ThreadSanitizer report is on PARSEC's own progress counter
(`cnt_enqueue`), as in PARSEC's build, none in the substituted queue.
dedup lifted ran on the Fedora disc at one and four threads under
`WTC_CHECK` and under ThreadSanitizer: no report, the archive PARSEC's. In
an untimed run on a-p13 (node 1 in the container, three runs each) the
two programs take as long as PARSEC's builds: they are coarse-grained,
far to the right of the knee in the README's "Where the gain goes", and the queue is
not where their time goes.
