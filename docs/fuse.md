# Running a consumer on its producer's thread

```sh
wtc-cc --report-fusion --check-queue llx::SpscRing:push:pop tick_to_trade.cpp -o t2t   # may it?
wtc-cc --fuse ring --check-queue llx::SpscRing:push:pop tick_to_trade.cpp -o t2t       # do it
```

Two threads that poll one queue pay for every element's way from core to
core. Where the consumer is rarely busy, it is quicker to run it where the
element is. `--fuse NAME` does that for the queue whose name in the fusion
report (fusion-report.md) has NAME in it, and changes nothing in the
program's own code. It may be given up to eight times, or as NAME,NAME. Where
one's consumer pushes to the next, a push runs the whole chain, each consumer
on top of the one before, and each goes to its own thread, and stays there, by
itself.

The consumer becomes a coroutine with a stack of its own. The producer's
thread enters it after each push; it comes back when it has found nothing,
done what it does then, and is about to look again, and where it yields or
sleeps. Its loop, its locals, the way it ends and what it does when it finds
the queue empty stay as written, and so does the queue. For the program this
is a schedule its two threads could have had. That one thread may stand for
two is not so in C++11's memory model as written, and is in RC11, which is
taken for granted here as in the fusion report (`fusion-report.md`, "The memory
model").

The consumer's thread stays, to be joined, pinned and named, and ends when
the consumer does. What the consumer does before it first comes to the queue
is done there, and so is its sleeping. Else that thread rests, and looks in
every 50 microseconds to every millisecond: where nobody has run the
consumer since, it does, for as long as there is something to take; and every
2 milliseconds whatever the producer does. So a consumer that waits for
something other than a push gets on, only later. A yield in the midst of its
work is let go for some microseconds; if it goes on waiting, it is on its own
thread that it does, and that keeps it until it has caught up.

What a queue's answers mean is read off the names and types of its
functions, and may be read wrongly. That costs time and nothing else: the
consumer leaves after 4096 looks at the queue whatever they said, and after
64 that took nothing.

## If the consumer waits for its producer

On the producer's thread it would wait for ever, for what that thread does
next. What such a wait looks like cannot be told from the code for certain:
five attackers in a row found forms that the check at the time let pass. So
the program looks after itself:

- A loop can only wait for another thread if something in it reads an atomic
  or a `volatile`, takes a lock, or calls code that is not read here. In each
  round of such a loop on the consumer's side, `--fuse` has the consumer ask
  whether it is wanted elsewhere.
- The consumer's own thread sees that the consumer has been on the producer's
  for two milliseconds of its processor time without coming back to the
  queue, and wants it. The consumer changes over at its next round, or when it
  lets go of a lock, and goes on on its own thread as in the program as
  written.
- Where the pop itself tries for a tenth of a millisecond or more before it
  says that there is nothing, each push would pay for that. After some of
  those the two run on a thread each as well.
- It comes back when it has caught up. The third time within a second it does
  not: from then on the two run on a thread each, as written.
- It stays where it is in the code of a `wtc::queue`.
- Where it does not come back for a second, the program says so on standard
  error, once, and aborts if `WTC_FUSE_ABORT` is set.

So a wait that is in the consumer's own code costs some milliseconds and no
more. Not helped, only told of:

- a consumer that waits inside another object file, in output (`write`, `send`
  or `printf` into what is full, until its producer empties it), or in a call of
  the C library's through a pointer;
- one that waits by a `longjmp` back;
- any consumer in a program that is linked with other libraries or objects
  than the C and C++ ones: their code may keep things of the thread it was
  called on, so the consumer is not moved;
- one whose functions a library calls while it holds a lock of its own: a
  memory resource under a pool, a stream's buffer, a function given to
  `dl_iterate_phdr` or `fopencookie`.

Nor is it moved out of a signal's handler that runs the same code. The handler
is told by its frame on the stack, not by the signals held back, which a program
may change as it likes; what the handler itself calls needs unwind tables for
that, which it has unless it was built without them.

## Calls that wait

Ahead of `read`, `recv` and `accept` the consumer goes to its own thread if
nothing has come, and ahead of `poll`, `select`, `epoll_wait` and of any sleep
where a time is given. Ahead of every other call of the C and C++ libraries
that is not known not to wait it goes there first, and the third time within a
second it stays: `fcntl` with `F_SETLKW` or `F_OFD_SETLKW`, `flock`, `lockf`,
`semop`, `msgrcv`, `mq_receive`, `eventfd_read`, `waitpid`, `system`, `popen`,
`connect`, `open`, `getaddrinfo`, `fgets`, `getline`, `scanf`, a stream's `>>`,
a file stream's constructor, a stream buffer's `sgetc`,
`posix_spawn` (it returns when the child has opened its files), `close` (of a
socket that lingers).
It is those that do not wait that are listed (`mayWait`, WTCFuse.cpp), so a name
that is missing there costs the gain and not the program; the compiler says
which it met. What a library in the system's directories has counts as well.
Refused are the waits below, for which there is no gain at all.

## Locks

Who holds a lock is known when the program runs, so nothing is asked of the
code. Each call by which the program's source file takes or lets go of a lock
goes to the runtime, which counts what each side holds: `pthread_mutex_`,
`pthread_rwlock_`, `pthread_spin_` and `mtx_` with all their kinds of `lock`,
and so everything `<mutex>` and `<shared_mutex>` have but `call_once`; and the
making of a function's static object, which others wait for.

- **The producer pushes with a lock in its hands.** The consumer is not run
  there; its own thread gets the element. The third time within a second the
  two run on a thread each from then on, as written. So a consumer never waits
  for its own producer's lock, nor gets a recursive one a second time.
- **The consumer takes a lock that knows its owner**: a recursive, an
  error-checking or a robust mutex, one that inherits a priority or has a
  ceiling, a reader-writer lock. The mutex itself says which it is. The consumer
  goes to its own thread first and takes it there. The third time within a
  second it stays there.
- **It takes a plain mutex or a spin lock.** It tries where it is, and if it has
  to wait long it goes to its own thread and waits there. It may change over
  with one in its hands: to the C library any thread may let go of such a one.
- **It comes to the queue with a lock held**: it does so on its own thread, for
  good. **It yields or sleeps with one**: on its own thread, and it goes on
  there until it holds none.
- A file's lock is not counted, for no thread owns it: it is a call that waits.

A lock handed from one thread to another, taken by the one and let go of by the
other, counts as held by the first for ever, which only costs the fusion. The
language and POSIX forbid it for all of these.

Refused is a lock where the consumer cannot be taken to its own thread:

- anywhere in the consumer, or perhaps there, if the program is linked with
  other libraries or objects than the C and C++ ones, is compiled with `-c`, or
  has its functions called by a library (above). A call through a pointer that
  may lead anywhere counts, if there is a lock in the source file at all;
- in what an element's own copy, move or destructor does, for any
  `wtc::queue` of the program, if the consumer uses one.

**Not seen**, and on your word: a lock that is taken inside a library or another
object file, or through an address from `dlsym`. If the producer holds
one at the push and the consumer waits for it, the program hangs; if it is a
recursive one, the consumer gets it as well. If the consumer comes to the queue
with one, another thread may let go of it. If the consumer waits for one whose
holder waits for the producer, it hangs. The standard library has such locks: a
stream's own, that of `std::atomic_load` of a `shared_ptr`. A lock made of a
`sem_t` or of an atomic is no lock here; the first is refused in the
consumer, for the second see below. Nor is one written in assembly: a consumer
with a jump within an asm statement is refused, since it may wait there.

To the C library the holder of a plain mutex is the thread that took it, which
may be the producer's. A program that looks into the mutex for it
(`m.__data.__owner == gettid()`) is told wrongly.

## Whether to

The gain is the crossing; the price is that the producer does both jobs. So
it is for a consumer that is rarely busy, or for `--fuse-elastic` (below)
where it is at times. Build both and measure.

Work that the consumer does when it has found nothing is done within the push
as well, and its producer waits for that.

An element that comes while the consumer's own thread is at it, once a
millisecond at most, crosses as before.

## As many cores as the load needs

On one thread the two have one core between them. When there is more to do
than that the program falls behind, where as written it would not. With
`--fuse-elastic` the consumer then goes to its own thread, and comes back when
it is calm:

- The producer times one push in four. The consumer may have three fifths of
  its time, or two fifths where the producer is itself a consumer. Where it is
  some 12 microseconds over that for a dozen pushes, with no pause to make up
  for it, it parts
  from its producer at once. A burst that is shorter is worked off in place.
- The consumer's own thread asks the same every millisecond, for a consumer
  that finds so much that it does not come out.
- On its own thread the consumer times one element in sixteen. Where it has
  had less than a quarter of its time to do for most of a tenth of a second,
  it joins its producer again.
- Where it does not get a processor of its own there, for the machine or the
  container is short of them, it goes back at once and tries again later, each
  time later: from 20 milliseconds to two seconds.

A pipeline of threads that poll thus takes one core while little happens and
one for each stage when much does. A program of three threads with 300 ns of
work in each of two stages, on four free cores that share a cache of a shared
machine, so only as an order of size:

| load, of one core | cores, as written | elastic | median, as written | elastic |
|---|---|---|---|---|
| 0.1 | 3.0 | 1.0 to 1.8 | 0.82 us | 0.70 us |
| 0.4 | 3.0 | 1.2 to 2.0 | 0.80 us | 0.70 to 0.81 us |
| 0.6 | 3.0 | 3.0 | 0.78 us | 0.78 us |
| 1.6 | 3.0 | 3.0 | 0.78 us | 0.82 us |

Where the load steps up from 0.1 to 1.6 the slowest element of the next five
milliseconds took 37 to 104 us, once 203, and 4 to 20 as written. With 64 elements at once
every millisecond it took 1.0 to 1.3 cores and 0.2 us by the median, and 2
cores and 3.4 us as written. A consumer that sleeps
until a push wakes it took 1.5 cores and 3 to 4 us at a load of 0.1.

## Refused, with an error

- what the report finds in the way;
- a queue with more than one thread on a side, or perhaps more, one of
  several made in one place, an operation that serves another queue too;
- a pop that may wait by itself: a semaphore, a call of
  itself, a loop not seen to end by what it counts;
- of a `wtc::queue`, any operation but `push` and `try_pop(T&)`, and any
  build with `-DWTC_CHECK`, which knows a queue's threads by what they run on;
- a queue that does not say whether there was an element: its pop returns
  neither a `bool`, a pointer nor a `std::optional`, and nothing else the
  consumer asks it does (`empty()`, `front()`, `size()`);
- a consumer that names what belongs to its thread: a thread-local variable,
  `std::call_once` and `pthread_once`, `sigsetjmp`, a context of its own
  (`swapcontext`), the locale, thread-specific data, the
  signal mask, `raise`, the core it is on, what is to happen at the thread's
  end. The compiler keeps the address of a thread-local across the switch.
  `errno` is asked for again, and is each side's own, but its address may not
  be kept;
- a consumer that waits to be told: a condition variable, a semaphore, a
  barrier, a future, the end of a thread, by any of the functions for it;
- a loop in the consumer that plainly waits for another thread, since it would
  only be taken away each time: one that does not come to the queue and asks
  an atomic, a `volatile` or a lock whether to go on. Let be is one that
  counts its rounds up to something fixed, that comes to yield or sleep (also
  `poll`, `select` and `epoll_wait`), or that is ahead of the first look at
  the queue;
- several queues that go round in a ring, request and reply say: each push
  would run on top of the other. Either of them alone is taken;
- a lock where the consumer cannot be moved (above), and a program that calls
  `flockfile`;
- the address of a part of the queue, a counter say, kept outside it;
- a consumer not started by one `std::thread` at one place, and a program
  that calls, or takes the address of, `pthread_kill`, `pthread_sigqueue`,
  `pthread_cancel` or `pidfd_send_signal`: the signal would miss the consumer,
  or its handler find the consumer at work on the thread it is meant for.

## On your word

The rest of what the report says to look at. What hangs, and is told of: the
waits above that are not helped.

What is slow:

- a lock written by hand with an atomic, held at the push, or by the consumer
  when it comes to the queue: up to ten seconds for a few thousand
  elements;
- a consumer that asks the queue something in a way that is not seen: through
  a pointer to a member function, or a pointer to the queue's base class that
  was kept somewhere. It is taken for one that does not come back;
- functions that call themselves or each other and might be a wait: each call
  asks how much stack is left. A list or a text gone through that way took some
  four to six times as long.

And what differs:

- the consumer's work delays its producer, its output included, and so does
  what it does when it finds nothing: once for each push. A pop that tries so
  many times makes all its tries there, where nothing can come: a thousand
  cost some 20 microseconds a push. Work the
  consumer keeps for when it is idle is done at a hundredth of its speed and
  less while pushes come all the time. A consumer that
  sleeps when it finds nothing costs its producer a system call for a push,
  and gains nothing: such a one is better left alone;
- code that is not in the module is not read: a thread-local in another
  object file is the producer's or the consumer's, whichever thread runs.
  The C library has such too: the text that `inet_ntoa` or `strerror`
  returned is overwritten by the other side's, if it is kept until the next
  element or the consumer changes threads before it is done with it;
- `exit()`, `quick_exit()`, `err()` and `errx()` in the consumer are done on
  its own thread, for what is destroyed then may wait for the producer. Where
  a library ends the program (`error()`, an `exit()` in another object file)
  that is the producer's thread, whose thread-locals are destroyed;
- a signal the producer blocks is blocked for the consumer too, and for a
  process it starts. The other way round, where the consumer's thread was
  started with signals blocked that are open at a push, the consumer is not run
  there: the handler may wait for what it is in the midst of. The third time
  within a second the two run on a thread each. For a consumer with any
  blocked each push asks the kernel, which takes some 60 ns;
- `fcntl` with `F_SETOWN_EX`, `timer_create` with `SIGEV_THREAD_ID` and
  `syscall` with `SYS_tgkill` and the like have a signal sent to one thread too.
  Which they do is seen when they are called: every consumer goes to its own
  thread first and stays there, so nothing is gained from then on. The call
  waits until the consumer is through with what it does on its producer's
  thread. It waits for a second at most where the consumer cannot be taken away
  (above), or where a signal's handler that has interrupted it makes the call:
  the signal may then find it there. Not seen is
  a signal sent to one thread by assembly, through `dlsym`, or by another
  object file;
- a call through a pointer to a member function is not followed, except the
  one the thread is started with, so what is refused above is not found in it;
- the processor time of the consumer's thread is not the consumer's, and a
  thread the consumer starts inherits the processors its producer may use;
- the stack is 16 MB, whatever the thread's was: a consumer that calls itself
  leaves its producer's thread when half of it is taken, and past that sleeps
  50 us at each call or more, on its own thread, so that a wait does not use up
  the rest. x86-64 Linux with
  libstdc++ only; eight consumers in a program at most. AddressSanitizer is not
  told of the stacks; ThreadSanitizer is.

## Tried on

`tick_to_trade` of `low-latency-cpp-examples` (d5a859b) and
`MarketMicrostructureEngine` (c6bbd0f), neither with a line changed, on 25
December 2026. Timings on a shared machine, so only the order of size counts.
What it gains hangs on where the two threads run. By the programs' own
measure, the median, on a machine with other work on it:

| | as written | fused |
|---|---|---|
| `tick_to_trade`, threads on cores that share a cache | 90 to 120 ns | 41 to 50 ns |
| the same, wherever the system puts them (mean) | 550 to 1200 ns | 50 ns |
| the same, one core for both | 3 ms | 50 ns |
| `mds_t2t` of `market-data-simulator` (cb7ab00), sharing a cache | 250 to 300 ns | 220 to 240 ns |
| the same, wherever the system puts them | 990 to 1730 ns | 230 ns |
| the same, its three threads on two cores | 3 ms | 220 to 240 ns |

`mds_t2t` has two queues; that is with the first of them fused, and the orders
it sends are the same. Where cores are short a `sched_yield` in the loop that
polls helps little, for the producer spins till its next tick is due as well.
`MarketMicrostructureEngine` handles a million events as fast as they are made:
0.5 to 0.8 s in place of 0.6 to 1.1.

Two things to weigh against it. A push replaced by hand with a call of the
consumer's body took about 20 ns in `tick_to_trade`, where `--fuse` takes 50.
And where the consumer does much for each element it gets slower: the trading
system of Packt's book, with a logger that does not hold it up, went from 5065
to 7055 ns (both 26 December, on a busy machine).

Seven attackers, one after the other, wrote 806 programs to break it. Of them
514 do what the original does, eight of those more than ten times slower; 284
are refused; and eight go wrong, each as said above. Three hang, and say so:
one reads an `eventfd`, one waits by a `longjmp`, one in a function called
through a pointer to a member. One called `exit()` (mended since), one has a thread-local in
another object file, one keeps the text of `strerror`, one asks for its
thread's processor time, and one has a thread started that inherits its
processors. Some that measure themselves, their drops and latencies, came out
otherwise on a busy machine and alike on a calmer one. An eighth
wrote 102 against several queues at once: 13 went wrong, by a lock held at a
push and taken two consumers on, by a mutex whose holder waits for the
producer, and by a producer that changes its signal mask. These are now right
or refused.

Locks were told from the code at first, by rules, and two more attackers broke
those: of 131 programs with locks that were taken 69 hung, or lost the lock
without a word. Since 26 December 2026 the runtime counts them. Of the 241
programs of theirs that were kept, 221 are taken now and are right in 60 runs
each, and 20 are refused. The next attacker wrote 294 against that: 26 went
wrong, by file locks and other calls that wait, by signals held back in a way
that was not seen, by a lock in assembly, and by reading a mutex's owner. But for
the last, which is named above, these are now right or refused. The one after found
four more kinds: a signal that only the producer's thread lets in,
`posix_spawn` with a named pipe to open, a stream with character traits of the
program's own, and a recursion that waits. The next pass broke two of those
again, by a signal sent to the producer's thread alone, and by the recursion on
one processor, and the one after by such a signal sent in ways that a rule for
the code did not see. They are right now.

The smallest of each kind are in `test/Integration/Fuse`. The
queues of rigtorp, folly, Boost.Lockfree and moodycamel (`ReaderWriterQueue`)
are taken as they are.

Of 24 queues in nine open trading projects, eight are taken. What refuses the
others is mostly what the analysis cannot tell: several queues made at one
place, or whether one thread is all there is on a side.

To run something in place and move it to a thread of its own when compiled-in
checks find that it waits is known from Optimistic Active Messages (Hsieh et
al., 1994; Wallach et al., PPoPP 1995), for short handlers in a language of
their own. Merging the threads of a program by a profile is Thread Tailor's
(ISCA 2010). A signal, tried first here, came in the midst of anything: of the
program's own handlers, of a library's work, of a `write`. A direct switch from
a push to its consumer is not new (Infopipes, Middleware 2001), nor is giving
way where a queue is found empty (TAPA, FCCM 2021). Both take a program written
for them.
