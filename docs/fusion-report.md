# Could the consumer run on the producer's thread?

An event that crosses a queue pays for the crossing. Where the consumer
has little to do and events are rare, running it in place of the push is
quicker. Whether the program can stand that is the question here:

```sh
wtc-cc --report-fusion --check-queue HPRingBuffer:push:pop main.cpp ... -o app
```

```
main.cpp:898:24: remark: wtc: fusion: queue the heap object made at main.cpp:898:24: running market_data_thread on its producers' threads: 2 things are in the way, 6 to look at
main.cpp:898:24: remark: wtc: fusion: in the way: several threads push
main.cpp:966:12: note: push on the thread of main
main.cpp:457:24: note: push on the thread of matching_engine_thread
```

Nothing is rewritten. Every queue the analysis knows is reported on: the
program's `wtc::queue`s, the known libraries' and those of `--check-queue`.

Merged, the producer and the consumer are one thread, so what they share
between them is no concern. What a third thread sees is.

## In the way

- Several threads certainly push, or pop: what arrives would arrive in
  another order.
- The consumer pushes to the same queue: the call would go round.
- The consumer's thread empties other queues too. Called at a push to this
  one, it would leave the others waiting for the next.
- The producer's thread itself empties another queue, whose pushes do not
  look whether there was room. It gets slower, so more is lost.

## To look at

What the analysis finds and cannot judge:

- how many threads push or pop is not known, or several may;
- the consumer waits, sleeps, does input or output, or calls code the
  module does not have. Merged by hand, a lock the producer holds at the push
  would hang; `--fuse` sees to that (fuse.md);
- loops with no fixed count. One that does not end would stop the producer
  too, and one that waits for the producer hangs;
- fields a third thread's code uses. Two threads may be seen in an order
  one thread is not (see below);
- fields only `main` uses beside them, or whose address is kept;
- the consumer asks which thread it is, sets its core, or names a
  thread-local variable;
- the consumer takes elements in several places, or leaves its loop on its
  own, and what its loop asks before each round;
- the consumer works when it finds the queue empty (it sends what it has
  gathered, say). Merged, it never finds it empty;
- the producer waits for a socket or a clock, and would come back late;
- the consumer reads the clock: a latency that included the crossing no
  longer would.

## What it does not say

- **"Nothing found" is no proof.** The fields are read by name, with the
  limits of the path report (path-report.md): classes the program copies
  are not followed, nor is a field reached under another type.
- **What if the consumer's thread stays**, for its other work. The report
  supposes it is gone. If it is not, all it shares with what moved is shared
  by two threads that did not share it before.
- **Whether it pays.** That depends on how often events come and how long
  the consumer takes; under load two threads win.
- **The memory model.** Running two threads as one is not sound in C++11's
  model as written, and is in RC11 (Lahav and others, PLDI 2017). The report
  assumes RC11.
- A producer that counts or drops what finds the queue full never does so
  any more. That is a run the program already allows.
- What is in the queue before the consumer starts is not looked at, nor
  exceptions that leave the consumer.
- A queue's push that returns nothing, or an index, hides what it does when
  full; the report says so.
- Two threads that a loop starts, or two `std::thread`s of one function, are
  one entry point where fields are concerned.

## Checked against readings by hand

On 25 December 2026, by reading. What the report should say was written down
before it existed, from a reading of the 16 conditions for three queues.

| Queue | By hand | The report |
|---|---|---|
| `MarketMicrostructureEngine`, main to its event loop | nothing in the way | the same |
| `HFT_exchange_simulator`, matching to market data | two producers at shutdown; orders dropped when matching slows | both in the way |
| `High-Frequency-Trading-Exchange-Engine`, matching to publisher | order of shutdown; sockets; orders lost when full; when to flush | nothing in the way, all four to look at |

Then eight queues the report was not made with, in four programs, were read
by someone who had not seen what it says of them (`low-latency-cpp-examples`
tick_to_trade; `HFTPerformance` hftperf, two; `tickstack` bench_sharded;
the trading side of the third program above, four). The reader named five
things that would make the merged program wrong with the consumer's thread
gone. The report has all five: two in the way, three to look at. It had also
said "several threads" push or pop where one does, for two of the queues;
such counts are now to look at, not in the way. It was also changed to say
that the consumer reads the clock, which the reader found and it had not.

Not reported, and found by the reader: a thread that waits for the queue to
be empty before it stops the program no longer waits for the work; locals of
the consumer's loop have to outlive one call; `exit()` called from the work
now runs on the producer's thread.

Seventeen small programs, each with a reason not to merge or none, are in
`test/Transforms/FusionReport`. Four of them the first version passed as
clean.
