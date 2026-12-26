# Related work

What the compiler does, claim by claim, against where each technique was
done before and what is different here. Every entry below was checked
against the paper's own page, its publisher's record or the project's
repository on 23 Oct 2026, those of sections 8 and 9 on 28 Nov 2026, and
those the list at the end dates 23 Dec 2026 on that day; the list carries
the links, and says which works were read only as abstracts. Papers
collected earlier are linked from `related-works/` and are not listed here
unless one of the sections needs them.

The scheme itself is not new. The compiler of HACL inferred which channels
are used once and gave them a cheaper representation, and its authors
measured the gain, between 1997 and 1999. A compiler that proves how each
synchronising object of a program is used, puts a specialised
implementation in its place and keeps the general one where the proof
fails was described for the channels of Concurrent ML in 2007, by the
number of processes that send and receive on each, and for the clocks of
X10 in 2009. This file said until 23 Dec 2026 that nobody had done it. What is
left to claim is narrower, and is listed under "What is open": the same
for C++ queues, with pointers and operating-system threads, in a compiler
measured end to end; the choice made when the queue is built, from a
counted spawn loop; and topology decided together with a proof that the
consumer does not keep the element. Lock removal by confinement, lock
coarsening, padding against false sharing and a measured choice between
executions proved equivalent are not new either.

## 1. Choosing a data structure's implementation per object

Where it was done: by a static analysis, for the channels of HACL and
Concurrent ML and the clocks of X10; for collections, statically in SETL
and by profile in Java and C++; for concurrent queues in libraries, by a
flag, a type or a constructor's argument, or at run time as the channel is
used. For the queues of C, C++, Rust or Go no compiler was found that
chooses by the threads on each side.

| Technique | Where | What WTC does differently |
|---|---|---|
| Static analysis finds each channel's topology (one-shot, one-to-one, fan-out, fan-in, many-to-many) and the compiler replaces the general channel by a specialised one | Specialization of CML Message-Passing Primitives (POPL 2007); a static bound on each channel's receivers and queued messages, for the same use, in Static Analysis of Communication for Asynchronous Concurrent Programming Languages (SAS 1995, abstract) | the closest work. The property it defines is that no two sends on a channel are concurrent; the static test for it is a count, at most one process that may send, so a channel handed from one sender to the next fails it, as it does here. It has one-shot channels, which WTC lacks. It is proved on a small typed language without the aliasing of C++, its channels were written by hand (3 to 4 times faster one-to-one), and the paper reports no program compiled end to end. WTC reads C++, decides where the element lives too, and is measured on programs; its analysis has no such proof and is wrong on some valid programs today (`audit.md`) |
| Type inference finds the channels used once, and the compiler gives them a buffer of one place, a send without the status check and, where it can, a plain call | the HACL compiler: Type-Based Analysis of Communication for Concurrent Programming Languages (SAS 1997, abstract); Type Reconstruction for Linear π-Calculus with I/O Subtyping (Information and Computation, 2000, read in its manuscript of 1999) | the earliest compiler found that chooses a channel's representation from an inferred fact and measures it: six programs on one processor, from 1.45 down to 0.57 s for the largest gain, from 2.49 to 2.45 s for the smallest. The fact is how often a channel is used, not by how many threads on each side, and the language has no pointers |
| Each clock (a barrier) analysed by model checking and its class replaced where it is created, the general one kept "when we are unsure" | Compile-Time Analysis and Specialization of Clocks in Concurrent Programs (CC 2009) | the same structure for another object: the facts are which operations are called and by whom, not how many threads are on each side, and nothing is said of elements |
| Whole-program analysis of LLVM IR for embedded systems: every task, queue and lock, and which tasks use each | ARA (OSPERT 2019), which says a queue's synchronisation "can be reduced if only one producer and one consumer is detected"; its POSIX model (OSPERT 2022); MultiSSE (RTAS 2023, abstract; Real-Time Systems, 2024), which elides locks and system calls on several cores | in the two ARA papers the reduction is proposed, and calls through function pointers stop the walk; the tool's repository does not have it: a queue is specialised there by whether it is created once with a known length (`classify_specializations_freertos.py`, read at its head of 30 Apr 2026), and an earlier branch only warns when a buffer has more than one reader or writer. MultiSSE has no queues |
| A sequential C++ class turned into a lock-free one, the compiler choosing among synchronisation schemes for each piece of code | Automating Non-Blocking Synchronization in Concurrent Data Abstractions (ASE 2019); extended in CPE 36(5), 2024 (abstract) | the choice follows from the class's code, for any callers; which threads use an object is not asked |
| The general operation replaced at link time by the member of a library family that fits its uses in the whole program | The Linda Alternative to Message-Passing Systems (Parallel Computing, 1994) | the choice there follows from the shape of the tuples, not from who communicates. Choosing by who does was proposed for Linda's compiler in 1987 (Implementation of Tuple Space Machines), and done at run time by 1992: a queue consumed by one process only is moved to that process's node, its synchronisation unchanged (Linda on Distributed Memory Multiprocessors) |
| Collection implementation chosen from a run-time profile of each allocation site | Chameleon (PLDI 2009); Brainy (PLDI 2011); CollectionSwitch (CGO 2018) | the choice is proved, not profiled: the set of threads that can reach each queue, from the program's spawns, so it does not rest on the input measured; and the structures are concurrent, where the choice changes the synchronisation, not the memory layout |
| Collection implementation chosen statically | Automatic Data Structure Selection in SETL (POPL 1979); collections as SSA values, MEMOIR (CGO 2024) and Automatic Data Enumeration for Fast Collections (CGO 2026) | sequential collections: the last leaves out any that escape, which "prevents transformation of collections shared among parallel threads" |
| Concurrent data structure synthesised from relational specifications, with lock placement chosen by an autotuner | Concurrent Data Representation Synthesis (PLDI 2012) | starts from an existing program and a fixed API, with no specification to write; the fact decided is how many threads are on each side, not how the relations are laid out |
| Single-consumer channel selected by a flag: `SingleReader` picks `SingleConsumerUnboundedChannel` | .NET `System.Threading.Channels` (`Channel.CreateUnbounded`) | the flag is inferred and checked; a program that sets the wrong one in .NET gets no diagnosis |
| Mailbox type declared in configuration: `SingleConsumerOnlyUnboundedMailbox` | Akka `akka.dispatch` (API 2.3 to 2.4; Pekko carries the same class) | the same: declared by a person, unchecked |
| Queue class picked when the queue is built, from the numbers of producers and consumers the caller states; objects narrowed by hand to the operations and threads a program needs | JCTools `QueueFactory` (deprecated since 3.0); Adjusted Objects (Middleware 2025) | the same choice at construction; the counts are read from the spawn loop instead of stated |
| Implementation changed while the object is in use | Adaptive Lock-Free Data Structures in Haskell (Haskell 2017), by contention; CoCo (ECOOP 2013), for Java collections; Parallelization of Dynamic Languages: Synchronizing Built-in Collections (OOPSLA 2018), when a second thread can reach the collection | no change after construction and no watching of the threads at run time; a program whose topology is not proved gains nothing, where these adapt |
| Single-producer push emitted by the compiler for a message that only one thread can be sending | Pony (ponyc 0.33.0), for constructor messages; the push has been an atomic exchange like the general one since April 2026, so that correctness does not rest on it | chosen per send, from syntax, on a queue that stays multi-producer; WTC chooses per queue, from the threads |
| One channel algorithm for every topology, on an infinite array with fetch-and-add counters | Fast and Scalable Channels in Kotlin Coroutines (PPoPP 2023) | the general-purpose queue here is of that family (a segmented fetch-and-add queue); WTC adds the step the library cannot take, replacing it with a single-producer ring where the program allows |
| Proposal to make filling a buffered channel from a slice one bulk copy, with batched sends offered as the alternative; a comment adds that a send on a channel that has not escaped could be inlined without its lock | Go issue 51553 (`cmd/compile,runtime: optimize channel filling idiom`) | the observation in the comment, that escape decides the synchronisation, carried through for every queue and both sides, rather than for one idiom |
| Channel that starts for one send, becomes a single-producer queue on the second and a multi-producer one when `Sender` is cloned; replaced in 2022 by `crossbeam-channel`, which fixes the structure at construction, for the trouble of "dynamic flavor upgrades" | Rust `std::sync::mpsc` (1.50 source; rust-lang/rust PR 93563) | the types carried the topology and the compiler checked them: neither end could be shared between threads (`Receiver` still cannot), so only `clone` could add a producer. C++ gives no such guarantee, and WTC has to prove it, for both sides |

The profile-driven selectors decide from measurements what to use, and
what they may switch between is fixed in advance: implementations of one
interface, equivalent by construction. In WTC's choice of a queue's
implementation legality is proved first, and no measurement decides it.
Measurements enter WTC elsewhere as fixed inputs or inside an
implementation: coarsening's cost model uses thresholds measured per class
of host (`decisions/0006`), and the ring's gate reads the producer's rate
as it runs (`runtime/stream_gate.hpp`). The delegation of critical sections
(section 8) is the one place where a run-time measurement of the program
decides whether a transformation applies: the runtime moves a mutex's
sections to a server only while the measured wait for the mutex says it
pays (PR #71), and it chooses only between a section run by its own thread
and by the server. That method is old. Dynamic Feedback (PLDI 1997)
compiles several lock-coarsening policies and runs the one that samples
cheapest; Eliminating Synchronization Bottlenecks in Object-Based Programs
Using Adaptive Replication (ICS 1999) proves which objects may be
replicated and replicates those found contended; Effective Fine-Grain
Synchronization for Automatically Parallelized Programs Using Optimistic
Synchronization Primitives (PPoPP 1997, TOCS 1999) selects a mechanism per
variable and parallel phase. Those three start from a serial program and
own every lock. GOCC, Optimistic Concurrency Control for Real-world Go
Programs (USENIX ATC 2021), starts from a threaded one, as WTC does, and
moves its mutexes to hardware transactions, which carry the safety.
Reactive Synchronization Algorithms (ASPLOS 1994, abstract) and Locking
Made Easy (Middleware 2016, abstract) switch protocols by contention in a
library.

## 2. Removing or weakening synchronisation by a proof of confinement

Where it was done: thoroughly, for Java, in the late 1990s; by speculation,
in the JVM, since deprecated; for reference counts, dynamically. None of it
applies to C++ as compiled today, and the parts of WTC that do this on
`std::mutex` and `std::shared_ptr` are a follow-up, not the paper's centre.

| Technique | Where | What WTC does differently |
|---|---|---|
| Escape analysis finds objects reachable from one thread; their monitors are removed | Escape Analysis for Java (OOPSLA 1999): 11% to 92% of lock operations removed; Removing Unnecessary Synchronization in Java (OOPSLA 1999) | the same reasoning on C++ pthread and `std::mutex` objects is the follow-up thesis |
| Synchronisation removed on objects that do escape: for each object, the thread allocation sites that may synchronise on it, and whether each runs more than once | Effective Synchronization Removal for Java (PLDI 2000, abstract; the method read in US patent 6665865) | the same count of threads per object, one set for the object where a queue needs one for each side, and used to remove a lock, not to choose an algorithm; the count per side is a small step from it |
| Biased locking: a monitor's first owner takes it without an atomic operation, speculatively | HotSpot; deprecated and disabled by JEP 374 (JDK 15, 2020): its gains "far less evident", its cost in maintenance too high | an argument for a static proof over a speculation: WTC decides at compile time and never has to revoke |
| Lock coarsening: several acquisitions of one lock merged into one | Lock Coarsening (JPDC 1998; LCPC 1996), which already warns that over-coarsening serialises and measures its cost | WTC's batching of critical sections is the same transformation, and choosing how far to coarsen by its measured cost is Dynamic Feedback (section 1); what is WTC's is a static estimate against a threshold measured per class of host, in W8 (a loss somewhere between 100 and 500 ns of work between sections, sooner with fewer threads), for which the 1998 paper gives no threshold |
| Reference count updated non-atomically by the owning thread, atomically by others | Biased Reference Counting (PACT 2018); adopted by CPython's free-threaded build (PEP 703) | dynamic, with a per-object owner; WTC would prove the owner statically for `shared_ptr` and emit no check at all (not built); the libstdc++ dispatch (`__libc_single_threaded`, PR 96817, 2020; `__gthread_active_p` before it) is per process, not per object |
| Non-atomic count where the object cannot be shared, by analysis | Dynamic Atomicity: Optimizing Swift Memory Management (DLS 2017): up to 220% on microbenchmarks; Counting Immutable Beans (IFL 2019) and Perceus (PLDI 2021), borrowed references and reuse in functional languages | the Swift work is a run-time check; the functional work has a type system to lean on; C++ has neither, and the question is whether its pointers leave enough precision, which the dynamic census here measures first |
| Static and run-time checks joined: what an analysis finds private to one thread is left unchecked, and the rest is told private or shared as the program runs | Enforcing Isolation and Ordering in STM (PLDI 2007, abstract), on the barriers of a transactional memory for Java; SharC: Checking Data Sharing Strategies for Multithreaded C (PLDI 2008), which infers for each unannotated type whether it is private or must be checked | between a proof and the speculation of biased locking and biased counting there is this third way, and for C it is taken. WTC has the static half alone: where the proof fails the general implementation stays, and a normal build does not watch the threads. SharC finds races and does not choose an implementation |
| The committee's view that compilers may optimise atomics under the as-if rule | N4455 (2015) and P0062 | WTC's read-modify-write to plain store on confined data is such an optimisation, with the proof the papers ask for; it is not measured yet |

## 3. Message memory crossing threads

Where it was done: in allocators built for producer-consumer traffic, in
languages with ownership types, by inference for actors, and by hand in
low-latency systems. The `eval-ablation` leg of 26 Oct measures what is at
stake: the element in the cell is 7.5× on the ring and 1.3× on the
segmented queue, and against a queue that allocates every element on the
heap the full step is 24×, which no allocator closes.

| Technique | Where | What WTC does differently |
|---|---|---|
| Allocator in which a free on another thread is a message back to the allocating thread's slab, batched and lock-free | snmalloc: A Message Passing Allocator (ISMM 2019) | the best an allocator can do when the element must cross; WTC avoids the crossing: the cell is the queue's, allocated once, and only the queue's memory moves. snmalloc is a baseline in the `eval-w1` and `eval-ablation` legs; the others run two or three allocators |
| Static analysis decides which data may be sent as a message and allocates it in a shared area | Message Analysis for Concurrent Programs Using Message Passing (TOPLAS 2006), for Erlang | the same question for C++ queues, answered the other way round: not where to allocate the message, but whether the consumer keeps it, so that it need not be allocated at all |
| Isolation types: a message has one owner at a time, checked statically | Kilim (ECOOP 2008); Singularity's channels and exchange heap (EuroSys 2006) | types the programmer writes; WTC infers the ownership (borrow, transfer, share) from the consumer's code and chooses the storage |
| Ownership inferred, with no annotations, by points-to and live-variable analysis: a message goes by reference when its sender does not use it again | SOTER, Inferring Ownership Transfer for Efficient Message Passing (PPoPP 2011), about 71% of the opportunities in its programs, most of them more than twice as fast as with deep copies; modular, in P# (PLDI 2015) | it asks about the sender and saves a copy; WTC asks whether the consumer keeps the element, and saves the allocation by moving it into the consumer's frame |
| A received buffer lent in place where every use of it reads a scalar, copied otherwise | the Zen compiler, PR 51 (merged 12 Oct 2026; not a paper) | the same question about the receiver, answered by syntax, for a language with actors built in; independent and earlier than the borrow analysis here by days |
| Data structures split into pools by a context-sensitive pointer analysis | Automatic Pool Allocation (PLDI 2005) | per data structure, not per thread pair; the pool here is the queue's own ring, and the decision is whether the consumer's frame can hold what it takes out |
| Pre-allocated entries in a ring, reused for every message | LMAX Disruptor (repository and documentation) | the technique, by hand, in Java; WTC applies it where it proves it safe, with the consumer's borrow checked |
| Single-producer ring with cache-aware temporal slipping; batched ring with backtracking | FastForward (PPoPP 2008); B-Queue (IJPP 2013) | the ceiling WTC's ring is measured against and, since 23 Oct, built on: it keeps a batch behind a streaming producer, polling at its rate, and reads a paced producer at once |
| Fetch-and-add ring queues as the general-purpose ceiling | LCRQ, Fast Concurrent Queues for x86 Processors (PPoPP 2013); LPRQ, The State-of-the-Art LCRQ Concurrent Queue Algorithm Does NOT Require CAS2 (PPoPP 2023), with its artifact (LCRQ, LPRQ, LSCQ, FAAArrayQueue, CC-Queue) | the general-purpose queue here is a segmented fetch-and-add queue of this family; the artifact's queues are baselines in W9 |

## 4. Stream and pipeline compilers

Where it was done: with a language for streams, or a compiler extracting
the pipeline; the questions were partition, placement and the number of
threads per stage. WTC takes the program's threads and queues as written
and asks a narrower question about each queue. Placement and stage fusion
were measured here and set aside: the placement effect disappears once the
element is in the cell, and fusing stages into one loop only pays below about 18 ns of work
a stage (README, W12). Running a consumer on its producer's thread is section 12.

| Technique | Where | What WTC does differently |
|---|---|---|
| Stream language compiled to cores with task, data and pipeline parallelism | StreamIt (ASPLOS 2006): 11.2x on 16 cores | a language; WTC reads pthreads and `std::thread` |
| Pipeline extracted from sequential loops by the compiler | Decoupled Software Pipelining (MICRO 2005) | the pipeline exists already; the queue's implementation is what changes |
| Cores assigned to stages by run-time feedback | Feedback-Directed Pipeline Parallelism (PACT 2010), on ferret and dedup among others; DoPE (PLDI 2011); Parcae (PLDI 2012) | the number of threads per stage is the program's; WTC proves what that number is on each side of each queue, and when it is set at run time, chooses the implementation then |
| Static analysis sets the length and policy of a task runtime's own queues | Task-Parallel Runtime System Optimization Using Static Compiler Analysis (CF 2017), in the Insieme compiler | the queues are the runtime's, one setting for the program, and every setting is legal; here they are the program's, and a wrong choice is a race |

## 5. False sharing

Not new. The compiler's alignment of fields by their owning thread is the
transformation the detectors below repair with; the only thing WTC adds is
that the thread walk already has the owners. On memcached no pair was found.

| Technique | Where |
|---|---|
| Detection by running threads as processes and comparing their writes; repair by isolating updates | Sheriff (OOPSLA 2011) |
| Prediction from one execution, for other layouts and line sizes | Predator (PPoPP 2014) |
| Hybrid detection and repair, grouping data by the threads that access it: 3.82x on average | Huron (PLDI 2019) |
| Detection in the coherence protocol | Leveraging Cache Coherence to Detect and Repair False Sharing On-the-fly (MICRO 2024) |

## 6. Progress and nonblocking checks

| Technique | Where | What WTC does differently |
|---|---|---|
| `[[clang::nonblocking]]` and `[[clang::nonallocating]]` verified at compile time; RealtimeSanitizer at run time | Clang Function Effect Analysis (Clang 20); RealtimeSanitizer | the same check, but its verdict on a queue operation depends on the implementation the compiler chose: a pop of the general-purpose queue blocks, a pop of the ring does not, a pop that returns a `shared_ptr` allocates, a transfer does not; the check is a consequence of the substitution, not a contribution of its own |
| Static detection of sleeping in atomic context in kernel modules: 401 bugs | DSAC (USENIX ATC 2018) | the same shape of reachability check, on a different property |
| Thread roles declared and checked for consistency with the code | Composable Thread Coloring (PPoPP 2010) | it infers too, the constraints of methods without annotations from their callers, but from a policy the programmer declares, and for Java; here no policy is needed, the program is C++, and the roles are the two sides of a queue. The declared-topology check (a tag written by hand against the proved threads) is the nearest thing to a coloring check, and is what thesis C would extend |
| ThreadSanitizer taught the rules of a single-producer single-consumer queue, and of a queue for many, so that it reports a queue used against its role | Embedding Semantics of the Single-Producer/Single-Consumer Lock-Free Queue into a Race Detection Tool (PMAM 2016, abstract); Enabling Semantics to Improve Detection of Data Races and Misuses of Lock-Free Data Structures (CCPE 2017, abstract) | theirs sees the threads of one run; the declared-topology check reads the module, and misses what the analysis misses (`audit.md`) |

## 7. Raising to a dialect

| Technique | Where | What WTC does differently |
|---|---|---|
| Fork-join parallelism represented in the compiler's IR so that it can be optimised across | Tapir (PPoPP 2017) | the same argument for queues, mutexes and thread spawns: as calls they are opaque, as operations they carry a contract (`decisions/0003`) and a progress answer |
| C raised to MLIR for polyhedral transformation; CUDA raised and retargeted to CPU threads, beating handwritten OpenMP by 58% on Rodinia | Polygeist (PACT 2021); High-Performance GPU-to-CPU Transpilation and Optimization via High-Level Parallel Constructs (PPoPP 2023) | WTC raises through ClangIR and lifts calls into a shim into dialect operations; its subject is shared-memory communication, which neither covers |
| SYCL modelled in MLIR dialects to analyse host and device together: up to 4.3x | Experiences Building an MLIR-Based SYCL Compiler (CGO 2024) | a model of the paper's shape: a dialect that lets the compiler see what the library hid |
| Static analyses in LLVM remove redundant ThreadSanitizer instrumentation on Memcached, Redis, SQLite and MySQL | Instrumentation Optimization for Practical Dynamic Race Detection (arXiv 2512.05555v2, 2026; Compiling Away the Overhead of Race Detection in its first version) | the same facts about threads and synchronisation serve a different end; a WTC analysis that proves confinement could feed that instrumentation (idea 18 of the audit) |

## 8. Delegation and combining

Where it was done: as locks and data-structure constructions that run
other threads' critical sections on one thread, written for by hand, or
with a tool or a lock interposed under unchanged code, or, since 2026, in
the kernel under unchanged binaries, with the sections it does not support
left out. What WTC adds is that the decision is made before the program
runs, per section, with a reason (`docs/delegation.md`): the section cannot
tell which thread runs it, waits for
no other thread but by locks it lets go, takes no recursive mutex and
lets no exception out, and every refusal names its reason; the build
names the mutex, and the runtime decides when to delegate from the
measured wait.

| Technique | Where | What it decides, and from what | What WTC does differently |
|---|---|---|---|
| Delegation: operations on shared data run by a server thread | ffwd: Delegation is (Much) Faster Than You Think (SOSP 2017) | nothing per program: the programmer rewrites each operation on the shared data as a request the server thread runs, through the library's interface | the sections are the program's own, found and outlined by the compiler and proved movable one by one; the server runs only while the mutex is contended, and a cold mutex gives its server up |
| Critical sections run as remote calls on a server core (its section 2.1) | Remote Core Locking (USENIX ATC 2012) | a profiler reports each lock's share of time in critical sections (its section 2.2); the developer chooses the locks, and a tool built with Coccinelle extracts their sections into functions, the values they need passed in a structure and a flag returned for which unlock ends a section, and generates a header in which the developer marks which locks become remote (its section 2.3) | the extraction is the same shape (the `wtc.delegate` operation's environment and exit number), but which sections may move is proved per section rather than chosen per lock by a person, and when they move is decided at run time |
| The thread that takes the lock combines the requests other threads published, running them for them | Flat Combining and the Synchronization-Parallelism Tradeoff (SPAA 2010); CC-Synch, Revisiting the Combining Synchronization Technique (PPoPP 2012) | nothing about programs: they are ways to build a concurrent object whose operations are requests | WTC starts from a mutex and the sections a program already has, and delegates to a server thread rather than to a combining client |
| Transparent delegation: a waiter's critical section run by the combiner, which switches to the waiter's stack, under unchanged lock calls (its section 3.1) | TCLocks, Ship your Critical Section, Not Your Data (OSDI 2023): the Linux kernel's spinlocks, mutexes and readers-writer semaphores, and in user space LiTL's `LD_PRELOAD` interposition (its section 5), measured on LevelDB's readrandom (its section 6.4) | combining is enabled only when more than two waiters are queued (its section 7, "Overhead at two–four cores"); it applies to the critical sections of every lock it replaces, unchanged | switching to the waiter's stack keeps the section's own stack and registers without a proof, but its section 7 ("TCLock vs 'current'") notes that the section runs on the combiner with Linux's `current` naming the combiner's task, so a permission check inside it reads the combiner's credentials; WTC refuses a section that can tell which thread runs it. Its LevelDB benchmark is the one WTC's delegation legs run, with LiTL's locks among the baselines (`benchmarks/results/2026-11-24-d4-delegate`) |
| Critical sections of unmodified binaries delegated by the kernel at the point of `futex_wake`, their instructions supervised in an in-kernel virtual machine | Binary Compatible Critical Section Delegation (PPoPP 2026, abstract) | it "can detect and safely exclude unsupported critical sections", at run time | refusing a section is therefore not WTC's alone; WTC refuses at compile time, says why, and needs no change to the kernel, but needs the source. The full text was not read, and the two were not compared |

## 9. Waiting: eventcounts and wait conditions

| Technique | Where | What it decides, and from what | What WTC does differently |
|---|---|---|---|
| An eventcount: a waiter announces itself, checks its condition again, and sleeps only if it still fails; a notifier wakes only when someone is announced | Synchronization with Eventcounts and Sequencers (CACM 1979); folly's `EventCount` (`folly/synchronization/EventCount.h`), "a condition variable for lock free algorithms" | nothing: a primitive the programmer builds a wait with | `runtime/waiter.hpp` is this primitive; WTC lifts a program's own `cv.wait(lock, pred)` onto it, proved legal from the class's members and their clients (the predicate pops an atomic queue on its own and reads atomic flags), and chooses spin or park from the threads at the wait's two ends and the affinity mask (`docs/lifting.md`, "Lifting a wait") |
| Implicit-signal monitors: the programmer writes the condition (`waituntil`), and the runtime decides which waiter to signal by tagging predicates | AutoSynch: An Automatic-Signal Monitor Based on Predicate Tagging (PLDI 2013) | whom to wake, at run time, from the predicates' tags | the program keeps its explicit condition variable; WTC recognises the wait and replaces it, and the waiter no longer takes the mutex |
| Signals placed statically in an implicit-signal monitor by symbolic reasoning, equivalent to the monitor as written | Expresso, Symbolic Reasoning for Automatic Signal Placement (PLDI 2018) | where to signal or broadcast, at compile time, from verification conditions over the monitor's predicates | the same direction, a wait made explicit and cheap by the compiler, from the opposite end: the input is a hand-built C++ object with its own mutex and condition variable, and what is proved is that the eventcount's wait is faithful to it for the program's clients, not that signals are placed minimally |

## 10. Reclamation

WTC does nothing here: the queues it substitutes bring their own scheme,
hazard pointers in the runtime, and no operation of the dialect names a
retirement or a protection. What a pass would have to improve on:

| Technique | Where | What it leaves to a compiler |
|---|---|---|
| The reader's fence of hazard pointers moved to the thread that reclaims | Fast Non-Intrusive Memory Reclamation for Highly-Concurrent Data Structures (ISMM 2016, abstract), by memory protection among other ways; Publish on Ping (PPoPP 2025), by signals, beside a version on Linux's `membarrier` like Folly's | protecting each node of a traversal no longer means a fence per node, so hoisting the protection out of the loop saves less than that |
| Objects freed a few at a time rather than in one batch | Are Your Epochs Too Epic? Batch Free Can Be Harmful (PPoPP 2024) | nothing: it is a change to the library |
| Reclamation inserted by a compiler | StackTrack (EuroSys 2014, abstract), over hardware transactions; Every Data Structure Deserves Lock-Free Memory Reclamation (OOPSLA 2018), an LLVM pass over the operations the programmer marks | the scheme is fixed, and which threads retire or read is not asked |
| Protection left out where the programmer says no other thread writes | `crossbeam_epoch::unprotected`; Linux's `rcu_dereference_protected`, its condition checked at run time by lockdep | the claim is made by hand |

## 11. Composing operations

WTC treats each operation on its own. Its contract promises nothing across
objects (`decisions/0003`), and two operations in a row are neither checked
nor joined, but for a run of pushes, or of critical sections, in a function
marked `WTC_BATCH`. Where more was
done:

| Technique | Where | How it relates |
|---|---|---|
| Several operations of a library made atomic by calls or locks that a compiler inserts, without rollback | Concurrent Libraries with Foresight (PLDI 2013); Automatic Scalable Atomicity via Semantic Locking (PPoPP 2015, abstract) | the programmer marks the sections; how many threads use the object is not used |
| Composed operations that are not atomic found, or repaired | Testing Atomicity of Composed Concurrent Operations (OOPSLA 2011); CHECK-THEN-ACT Misuse of Java Concurrent Collections (ICST 2013), which has the emptiness test before a pop among its idioms; Flint (OOPSLA 2014, abstract), for maps | the second reports cases its developers called safe because only one thread writes, which is the fact WTC's analysis computes |
| Operations of nonblocking structures composed into transactions at run time | Transactional Composition of Nonblocking Data Structures (SPAA 2023) | about 2.2× the cost of the operations done one after the other |

## 12. Running a consumer on its producer's thread

That two threads which hand each other work are better run as one is old, and
so is changing between the two while the program runs. What was found takes a
program written for it, or fixes at compile time what `--fuse` lets change.

| Technique | Where | What WTC does differently |
|---|---|---|
| A producer that meets a full queue makes a task of the consumer and switches to it on the same core | BLQ (CC 2024), in a stream runtime derived from RaftLib | the nearest to `--fuse`; the program is written for the runtime, here it is `std::thread` code that stays as it is |
| A thread runs the operators downstream of it until it meets a queue, and the number of threads follows the load | Low-synchronization elastic scheduling in IBM Streams (PLDI 2017) | a stream language and its runtime; `--fuse-elastic` does it for a C++ program's own threads |
| Threads fused by a compiler pass, rare parts left to coroutines | Software Simultaneous Multithreading Through Compilation (thesis, Delaware 2018), on LLVM | aims at a core's idle units, not at the hand-over |
| Communicating processes fused into one, statically | SHIM (LCTES 2006), up to 12x | a language whose processes are deterministic; no way back to two threads |
| Agents on three threads, two or one, by a setting | Aeron's `ThreadingMode` | the program is built for it: this is what is done in practice, by hand |
| Cores added by utilisation and given back with some slack | Arachne (OSDI 2018) | the program uses its threads; the question is that of `--fuse-elastic` |

Written by hand, the fusion is faster: in `tick_to_trade` a direct call in
place of the push took about 20 ns where `--fuse` takes 50 (26 Dec 2026, a busy
machine, a clock that steps by 10 ns). What the compiler offers is that nobody
has to change the program, or prove that it may be changed.

## What is open

Claims for which the searches of 23 Oct and 23 Dec found no prior work:

- a queue's implementation chosen by the threads proved on each side **for
  C, C++, Rust or Go**, in a compiler that builds whole programs and is
  measured on them. The scheme is that of POPL 2007 and CC 2009; what is
  new is that it is done on C++. It holds as far as the analysis does, and
  on valid programs it still errs (`audit.md`, "Still open");
- the producer or consumer count behind that choice read, when the queue is
  built, from the bound of a counted spawn loop (`decisions/0005`): the
  shape of spdlog's thread pool, whose number of workers is only known when
  the pool is built. Choosing at construction from stated counts is
  JCTools';
- topology and the consumer's ownership decided together, so that the
  message goes from the channel's cell to the consumer's frame and nothing
  is allocated: the works above treat one or the other.

A `std::shared_ptr` whose count is proved to be touched by one thread and
made non-atomic statically, in C++, was not found either. It is an idea
here, not a claim: nothing of it is built.

The searches have limits. The titles of the main conferences of 2015 to 2026
were filtered by keyword, and earlier years were reached only through
citations. A Foundation for Advanced Compile-Time Analysis of Linda Programs
(LCPC 1991, <https://doi.org/10.1007/BFb0038678>) was not read, and is the
likeliest place for a further precedent. For the works marked "abstract" the
difference stated is from the abstract.

## Threats

- Rust's types show that a channel's one consumer can be carried by a type
  and checked, and .NET's `SingleReader` that it can be declared; the
  answer is that C++ has no such type and the flag is checked by nothing,
  and that neither decides where the element lives.
- The analysis this file compares favourably with a flag or a profile is not
  itself proved sound: reviews in December found valid programs whose queues were
  specialised wrongly. Those are mended (`audit.md`); that no more are left
  is not shown.
- Kotlin's channels and the LPRQ family show that a general-purpose queue
  can be fast. The ablation answers part of it: with the element already in
  the cell, the topology (synchronisation for one producer and one
  consumer) is the larger step, 8.4× against 2.1× for the pop form; the
  cell is most of the gain only against a queue that allocates per
  element. W9 puts the general-purpose queue ahead of LCRQ with separate
  producer and consumer threads, in rows where the shim allocates on the
  consumer's side and the libraries on the producer's; in the pairwise
  workload it trails LCRQ, LPRQ and the fetch-and-add array queue
  (0.69–0.84×) and is ahead of LSCQ (1.18×).
- The confinement proofs for `std::mutex` and `shared_ptr` are escape
  analysis of 1999 on a new language; they are presented as a follow-up,
  with the dynamic census first, and not as the paper's claim.
- Lock coarsening and false-sharing padding are old; they are kept as
  consequences of the thread walk, and the README says so.

## Sources

Checked on 23 Oct 2026 against the pages linked.

- Chameleon: Adaptive Selection of Collections. PLDI 2009. <https://doi.org/10.1145/1542476.1542522>
- Brainy: Effective Selection of Data Structures. PLDI 2011. <https://doi.org/10.1145/1993498.1993509>
- CollectionSwitch: A Framework for Efficient and Dynamic Collection Selection. CGO 2018. <https://doi.org/10.1145/3168825>
- Concurrent Data Representation Synthesis. PLDI 2012. <https://doi.org/10.1145/2254064.2254114>
- .NET `Channel.CreateUnbounded` and `UnboundedChannelOptions.SingleReader`. <https://source.dot.net/System.Threading.Channels/System/Threading/Channels/Channel.cs.html>
- Akka `SingleConsumerOnlyUnboundedMailbox`. <https://doc.akka.io/japi/akka/2.4/akka/dispatch/SingleConsumerOnlyUnboundedMailbox.html>
- Fast and Scalable Channels in Kotlin Coroutines. PPoPP 2023. <https://doi.org/10.1145/3572848.3577481>
- cmd/compile,runtime: optimize channel filling idiom. golang/go issue 51553. <https://github.com/golang/go/issues/51553>
- Merge crossbeam-channel into `std::sync::mpsc`. rust-lang/rust PR 93563. <https://github.com/rust-lang/rust/pull/93563>
- Escape Analysis for Java. OOPSLA 1999. <https://doi.org/10.1145/320385.320386>
- Removing Unnecessary Synchronization in Java. OOPSLA 1999. <https://doi.org/10.1145/320384.320388>
- JEP 374: Deprecate and Disable Biased Locking. <https://openjdk.org/jeps/374>
- Lock Coarsening: Eliminating Lock Overhead in Automatically Parallelized Object-Based Programs. JPDC 49, 1998. <https://doi.org/10.1006/jpdc.1998.1441>
- Biased Reference Counting: Minimizing Atomic Operations in Garbage Collection. PACT 2018. <https://doi.org/10.1145/3243176.3243195>
- PEP 703: Making the Global Interpreter Lock Optional in CPython. <https://peps.python.org/pep-0703/>
- libstdc++: Use `__libc_single_threaded` to optimise atomics (PR 96817). <https://gcc.gnu.org/pipermail/gcc-patches/2020-October/555234.html>
- Dynamic Atomicity: Optimizing Swift Memory Management. DLS 2017. <https://sigplan.org/OpenTOC/dls17.html>
- Counting Immutable Beans: Reference Counting Optimized for Purely Functional Programming. IFL 2019. <https://arxiv.org/abs/1908.05647>
- Perceus: Garbage Free Reference Counting with Reuse. PLDI 2021. <https://pldi21.sigplan.org/details/pldi-2021-papers/7/Perceus-Garbage-Free-Reference-Counting-with-Reuse>
- N4455: No Sane Compiler Would Optimize Atomics. WG21, 2015. <https://wg21.link/n4455>
- snmalloc: A Message Passing Allocator. ISMM 2019. <https://conf.researchr.org/details/ismm-2019/ismm-2019-papers/3/snmalloc-A-Message-Passing-Allocator>
- Message Analysis for Concurrent Programs Using Message Passing. TOPLAS 28(4), 2006. <https://doi.org/10.1145/1146813>
- Kilim: Isolation-Typed Actors for Java. ECOOP 2008. <https://www.cl.cam.ac.uk/~am21/papers/ecoop08.pdf>
- Language Support for Fast and Reliable Message-based Communication in Singularity OS. EuroSys 2006. <https://www.microsoft.com/en-us/research/?p=150251>
- Automatic Pool Allocation: Improving Performance by Controlling Data Structure Layout in the Heap. PLDI 2005. <https://doi.org/10.1145/1064978.1065027>
- LMAX Disruptor. <https://github.com/LMAX-Exchange/disruptor>
- FastForward for Efficient Pipeline Parallelism: A Cache-Optimized Concurrent Lock-Free Queue. PPoPP 2008. <https://scholar.colorado.edu/downloads/v405sb189>
- B-Queue: Efficient and Practical Queuing for Fast Core-to-Core Communication. IJPP 41, 2013. <https://doi.org/10.1007/s10766-012-0213-x>
- Fast Concurrent Queues for x86 Processors. PPoPP 2013. <https://doi.org/10.1145/2442516.2442527>
- The State-of-the-Art LCRQ Concurrent Queue Algorithm Does NOT Require CAS2. PPoPP 2023. <https://ppopp23.sigplan.org/details/PPoPP-2023-papers/2/The-State-of-the-Art-LCRQ-Concurrent-Queue-Algorithm-Does-NOT-Require-CAS2>; artifact <https://zenodo.org/records/7337237>
- Exploiting Coarse-Grained Task, Data, and Pipeline Parallelism in Stream Programs. ASPLOS 2006. <https://www.microsoft.com/en-us/research/?p=341351>
- Automatic Thread Extraction with Decoupled Software Pipelining. MICRO 2005. <https://collaborate.princeton.edu/en/publications/automatic-thread-extraction-with-decoupled-software-pipelining/>
- Feedback-Directed Pipeline Parallelism. PACT 2010. <https://utw10235.utweb.utexas.edu/pub/suleman_pact10.pdf>
- Parallelism Orchestration Using DoPE: The Degree of Parallelism Executive. PLDI 2011. <https://doi.org/10.1145/1993316.1993502>
- Parcae: A System for Flexible Parallel Execution. PLDI 2012. <https://liberty.princeton.edu/Publications/pldi12_parcae.pdf>
- Sheriff: Precise Detection and Automatic Mitigation of False Sharing. OOPSLA 2011. <https://2011.splashcon.org/details/oopsla-2011-papers/1/Sheriff-Precise-Detection-and-Automatic-Mitigation-of-False-Sharing>
- Predator: Predictive False Sharing Detection. PPoPP 2014. <https://people.cs.umass.edu/~emery/pubs/Predator-ppopp14.pdf>
- Huron: Hybrid False Sharing Detection and Repair. PLDI 2019. <https://doi.org/10.1145/3314221.3314644>
- Leveraging Cache Coherence to Detect and Repair False Sharing On-the-fly. MICRO 2024. <https://doi.org/10.1109/MICRO61859.2024.00066>
- Clang Function Effect Analysis. <https://clang.llvm.org/docs/FunctionEffectAnalysis.html>; RealtimeSanitizer. <https://clang.llvm.org/docs/RealtimeSanitizer.html>
- DSAC: Effective Static Analysis of Sleep-in-Atomic-Context Bugs in Kernel Modules. USENIX ATC 2018. <https://www.usenix.org/conference/atc18/presentation/bai>
- Composable Thread Coloring. PPoPP 2010. <https://doi.org/10.1145/1693453.1693485>
- Tapir: Embedding Fork-Join Parallelism into LLVM's Intermediate Representation. PPoPP 2017. <https://www.csail.mit.edu/node/7782>
- Polygeist: Raising C to Polyhedral MLIR. PACT 2021. <https://research.google/pubs/polygeist-raising-c-to-polyhedral-mlir/>
- High-Performance GPU-to-CPU Transpilation and Optimization via High-Level Parallel Constructs. PPoPP 2023. <https://ppopp23.sigplan.org/details/PPoPP-2023-papers/10/High-Performance-GPU-to-CPU-Transpilation-and-Optimization-via-High-Level-Parallel-Co>
- Experiences Building an MLIR-Based SYCL Compiler. CGO 2024. <https://arxiv.org/abs/2312.13170>
- Instrumentation Optimization for Practical Dynamic Race Detection. arXiv 2512.05555v2, 2026 (v1, 2025: Compiling Away the Overhead of Race Detection). <https://arxiv.org/abs/2512.05555>

Added on 28 Nov 2026, checked that day:

- ffwd: Delegation is (Much) Faster Than You Think. SOSP 2017. <https://doi.org/10.1145/3132747.3132771>
- Remote Core Locking: Migrating Critical-Section Execution to Improve the Performance of Multithreaded Applications. USENIX ATC 2012. <https://www.usenix.org/system/files/conference/atc12/atc12-final237.pdf>
- Flat Combining and the Synchronization-Parallelism Tradeoff. SPAA 2010. <https://doi.org/10.1145/1810479.1810540>
- Revisiting the Combining Synchronization Technique. PPoPP 2012. <https://doi.org/10.1145/2145816.2145849>
- Ship your Critical Section, Not Your Data: Enabling Transparent Delegation with TCLocks. OSDI 2023. <https://rs3lab.github.io/TCLocks>; code <https://github.com/rs3lab/TCLocks>
- Synchronization with Eventcounts and Sequencers. CACM 22(2), 1979. <https://doi.org/10.1145/359060.359076>
- folly `EventCount`. <https://github.com/facebook/folly/blob/main/folly/synchronization/EventCount.h>
- AutoSynch: An Automatic-Signal Monitor Based on Predicate Tagging. PLDI 2013. <https://doi.org/10.1145/2491956.2462175>
- Symbolic Reasoning for Automatic Signal Placement. PLDI 2018. <https://doi.org/10.1145/3192366.3192395>

Added on 23 Dec 2026, checked that day. "Abstract": only the abstract was
read.

- Specialization of CML Message-Passing Primitives. POPL 2007. <http://people.cs.uchicago.edu/~jhr/papers/2007/popl-cml-opt.pdf>
- Static Analysis of Communication for Asynchronous Concurrent Programming Languages. SAS 1995. Abstract, of its technical report. <https://doi.org/10.1007/3-540-60360-3_42>, <https://library.t.u-tokyo.ac.jp/cslib/tech-reports/TR95-04-abstract.html>
- Compile-Time Analysis and Specialization of Clocks in Concurrent Programs. CC 2009. <https://www.cs.columbia.edu/~sedwards/papers/vasudevan2009compile-time.pdf>
- Type-Based Analysis of Communication for Concurrent Programming Languages. SAS 1997. Abstract, of its technical report. <https://doi.org/10.1007/BFb0032742>, <https://library.t.u-tokyo.ac.jp/cslib/tech-reports/TR97-03-abstract.html>
- Type Reconstruction for Linear π-Calculus with I/O Subtyping. Information and Computation 161(1), 2000. <https://doi.org/10.1006/inco.2000.2872>; read in the manuscript of Nov 1999. <https://web.archive.org/web/20150914143640/http://www.yl.is.s.u-tokyo.ac.jp/~koba/papers/LinearPi-typeinf.ps.gz>
- ARA: Automatic Instance-Level Analysis in Real-Time Systems. OSPERT 2019. <https://ospert19.tudos.org/ospert19-proceedings.pdf>
- RTOS-Independent Interaction Analysis in ARA. OSPERT 2022. <https://cs-people.bu.edu/rmancuso/files/papers/ospert22-proceedings.pdf>; the tool. <https://github.com/luhsra/ara>
- MultiSSE: Static Syscall Elision and Specialization for Event-Triggered Multi-Core RTOS. RTAS 2023. Abstract. <https://doi.org/10.1109/RTAS58335.2023.00028>; Applied Static Analysis and Specialization of Cross-Core Syscalls for Multi-Core AUTOSAR OS. Real-Time Systems, 2024. <https://doi.org/10.15488/21711>
- Automating Non-Blocking Synchronization in Concurrent Data Abstractions. ASE 2019. <https://par.nsf.gov/servlets/purl/10176548>
- Compiler-Driven Approach for Automating Nonblocking Synchronization in Concurrent Data Abstractions. Concurrency and Computation: Practice and Experience 36(5), 2024. Abstract. <https://doi.org/10.1002/cpe.7935>
- The Linda Alternative to Message-Passing Systems. Parallel Computing 20, 1994. <https://cs.unc.edu/~stotts/COMP590-059-f21/slides/linda-1994.pdf>, <https://doi.org/10.1016/0167-8191(94)90032-9>
- Implementation of Tuple Space Machines. Dissertation, Yale research report 567, 1987. <https://web.archive.org/web/2010/http://www.cs.yale.edu/publications/techreports/tr567.pdf>
- Linda on Distributed Memory Multiprocessors. Dissertation, Yale research report 931, 1992. <https://web.archive.org/web/2010/http://www.cs.yale.edu/publications/techreports/tr931.pdf>
- Enforcing Isolation and Ordering in STM. PLDI 2007. Abstract. <https://doi.org/10.1145/1250734.1250744>
- SharC: Checking Data Sharing Strategies for Multithreaded C. PLDI 2008. <https://doi.org/10.1145/1375581.1375600>; read as its technical report. <http://www2.eecs.berkeley.edu/Pubs/TechRpts/2008/EECS-2008-25.pdf>
- Automatic Data Structure Selection in SETL. POPL 1979. <https://static.aminer.org/pdf/20170130/pdfs/popl/y1ocvpiq4qdmwkl69uzig5bdtwnfumfe.pdf>, <https://doi.org/10.1145/567752.567771>
- Representing Data Collections in an SSA Form (MEMOIR). CGO 2024. <https://users.cs.northwestern.edu/~simonec/files/Research/papers/MEMORY_CGO_2024.pdf>
- Automatic Data Enumeration for Fast Collections. CGO 2026. <https://users.cs.northwestern.edu/~simonec/files/Research/papers/MEMORY_CGO_2026.pdf>
- JCTools `QueueFactory`, 3.3.0. <https://github.com/JCTools/JCTools/blob/v3.3.0/jctools-core/src/main/java/org/jctools/queues/QueueFactory.java>
- Adjusted Objects: An Efficient and Principled Approach to Scalable Programming. Middleware 2025. <https://arxiv.org/abs/2504.19495>
- Adaptive Lock-Free Data Structures in Haskell: A General Method for Concurrent Implementation Swapping. Haskell 2017. <https://arxiv.org/abs/1708.02318>
- CoCo: Sound and Adaptive Replacement of Java Collections. ECOOP 2013. <https://web.cs.ucla.edu/~harryxu/papers/xu-ecoop13.pdf>
- Parallelization of Dynamic Languages: Synchronizing Built-in Collections. OOPSLA 2018. <https://doi.org/10.1145/3276478>
- Pony: the push for constructor messages in ponyc 0.33.0. <https://github.com/ponylang/ponyc/blob/0.33.0/src/libponyc/codegen/gencall.c>; Strengthen memory ordering on runtime queue pushes, PR 5245. <https://github.com/ponylang/ponyc/pull/5245>
- Rust `std::sync::mpsc`, source of 1.50. <https://github.com/rust-lang/rust/blob/1.50.0/library/std/src/sync/mpsc/mod.rs>; `Receiver`. <https://doc.rust-lang.org/std/sync/mpsc/struct.Receiver.html>
- Dynamic Feedback: An Effective Technique for Adaptive Computing. PLDI 1997. <https://people.csail.mit.edu/rinard/paper/pldi97.pdf>
- Eliminating Synchronization Bottlenecks in Object-Based Programs Using Adaptive Replication. ICS 1999. <https://people.csail.mit.edu/rinard/paper/ics99.pdf>
- Effective Fine-Grain Synchronization for Automatically Parallelized Programs Using Optimistic Synchronization Primitives. PPoPP 1997; TOCS 1999. <https://people.csail.mit.edu/rinard/paper/tocs99.optimisticsynchronization.pdf>
- Optimistic Concurrency Control for Real-world Go Programs. USENIX ATC 2021. <https://www.usenix.org/system/files/atc21-zhang-zhizhou.pdf>
- Reactive Synchronization Algorithms for Multiprocessors. ASPLOS 1994. Abstract. <https://doi.org/10.1145/195473.195490>
- Locking Made Easy. Middleware 2016. Abstract. <https://doi.org/10.1145/2988336.2988357>
- Effective Synchronization Removal for Java. PLDI 2000. Abstract. <https://doi.org/10.1145/349299.349327>; the method in US patent 6665865. <https://patents.google.com/patent/US6665865B1/en>
- Inferring Ownership Transfer for Efficient Message Passing (SOTER). PPoPP 2011. <http://osl.cs.illinois.edu/media/papers/negara-2011-ppopp-inferring_ownership_transfer_for_efficient_message_passing.pdf>
- Asynchronous Programming, Analysis and Testing with State Machines (P#). PLDI 2015. <https://www.doc.ic.ac.uk/~afd/papers/2015/PLDI_PSharp.pdf>
- actors: leave a received buffer the behaviour only reads in its message. The Zen compiler, PR 51, 2026. <https://github.com/lantos1618/zen/pull/51>
- Task-Parallel Runtime System Optimization Using Static Compiler Analysis. CF 2017. <https://zenodo.org/records/1156950>
- Embedding Semantics of the Single-Producer/Single-Consumer Lock-Free Queue into a Race Detection Tool. PMAM 2016. Abstract. <https://doi.org/10.1145/2883404.2883406>
- Enabling Semantics to Improve Detection of Data Races and Misuses of Lock-Free Data Structures. Concurrency and Computation: Practice and Experience, 2017. Abstract. <https://doi.org/10.1002/cpe.4114>
- Binary Compatible Critical Section Delegation. PPoPP 2026. Abstract. <https://ppopp26.sigplan.org/details/PPoPP-2026-papers/29/Binary-Compatible-Critical-Section-Delegation>
- Fast Non-Intrusive Memory Reclamation for Highly-Concurrent Data Structures. ISMM 2016. Abstract. <https://doi.org/10.1145/2926697.2926699>
- Publish on Ping: A Better Way to Publish Reservations in Memory Reclamation for Concurrent Data Structures. PPoPP 2025. <https://arxiv.org/abs/2501.04250>
- Are Your Epochs Too Epic? Batch Free Can Be Harmful. PPoPP 2024. <https://doi.org/10.1145/3627535.3638491>
- StackTrack: An Automated Transactional Approach to Concurrent Memory Reclamation. EuroSys 2014. Abstract. <https://doi.org/10.1145/2592798.2592808>
- Every Data Structure Deserves Lock-Free Memory Reclamation. OOPSLA 2018. <https://arxiv.org/abs/1808.06348>
- crossbeam-epoch, `unprotected`. <https://docs.rs/crossbeam-epoch/latest/crossbeam_epoch/fn.unprotected.html>
- RCU and lockdep checking. <https://docs.kernel.org/RCU/lockdep.html>
- Concurrent Libraries with Foresight. PLDI 2013. <https://csaws.cs.technion.ac.il/~yahave/papers/pldi13.pdf>
- Automatic Scalable Atomicity via Semantic Locking. PPoPP 2015. Abstract. <https://doi.org/10.1145/2688500.2688511>
- Testing Atomicity of Composed Concurrent Operations. OOPSLA 2011. <https://csaws.cs.technion.ac.il/~yahave/papers/oopsla11-atomicity.pdf>
- CHECK-THEN-ACT Misuse of Java Concurrent Collections. ICST 2013. <http://dig.cs.illinois.edu/papers/checkThenAct.pdf>
- Flint: Fixing Linearizability Violations. OOPSLA 2014. Abstract. <https://doi.org/10.1145/2660193.2660217>
- Transactional Composition of Nonblocking Data Structures. SPAA 2023. <https://arxiv.org/abs/2301.00996>

Section 12, checked on 26 Dec 2026:

- BLQ: Light-Weight Locality-Aware Runtime for Blocking-Less Queuing. CC 2024. <https://utw10244.utweb.utexas.edu/pubs/CC_2024_BLQ.pdf>
- Low-Synchronization, Mostly Lock-Free, Elastic Scheduling for Streaming Runtimes. PLDI 2017. <https://www.scott-a-s.com/files/pldi2017_lf_elastic_scheduling.pdf>
- Software Simultaneous Multithreading Through Compilation. Thesis, University of Delaware, 2018 (abstract and the start of chapter 5 read). <https://udspace.udel.edu/server/api/core/bitstreams/ea73a852-da53-4e44-93e6-828d55136328/content>
- Efficient Code Generation from SHIM Models. LCTES 2006 (introduction read). <https://www.cs.columbia.edu/~sedwards/papers/edwards2006efficient.pdf>
- Aeron `ThreadingMode`. <https://github.com/aeron-io/aeron/blob/master/aeron-driver/src/main/java/io/aeron/driver/ThreadingMode.java>
- Arachne: Core-Aware Thread Management. OSDI 2018. <https://www.usenix.org/system/files/osdi18-qin.pdf>
