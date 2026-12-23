# The verdict sweep

`sweep.py` compiles small programs with `wtc-cc`, runs them, and says where
a verdict was wrong. It answers the question the lit tests cannot: not
"does this program still get this remark" but "is there a construct after
which the analysis is wrong". The first runs, on 23 December 2026, found
wrong verdicts that reading the passes had not.

```sh
python3 tools/verdict-sweep/sweep.py --wtc-cc "tools/wtc-cc --toolchain /opt/llvm"
python3 tools/verdict-sweep/sweep.py --quick --wtc-cc "..."     # what check-wtc runs
python3 tools/verdict-sweep/sweep.py --wtc-cc "..." escape/     # one family
python3 tools/verdict-sweep/sweep.py --tsan clang++-18          # the programs, not the compiler
```

It runs in the toolchain image and needs nothing but Python. The full sweep
takes some ten minutes on six processors; it is run by hand, before a
change to the ownership, borrow, points-to or batching passes is merged.

## What it does

`programs.py` holds the programs as tables, one line a feature, in families:

| Family | Each program |
|:--|:--|
| `move` | makes a pointer point to another queue behind the analysis's back: every way to write it, in every place it can be kept |
| `escape` | lets a queue's address out to another file, linked and with `-c` |
| `thread` | starts a second producer, or reaches one, in some way |
| `bound` | writes a spawn loop's bound where the choice at construction may not see it |
| `borrow` | holds a popped element over the next pop |
| `destroy` | holds a popped element while the queue goes away |
| `ordinary` | is a plain program that was once wrong: a class whose constructor another file calls too, an inline factory, a queue replaced or deleted while its element is read, a plugin |
| `batch` | pushes from a `WTC_BATCH` loop whose pushes may not be held back |
| `precise` | does nothing that should cost the verdict: here a queue left general is the failure |

Features are not combined beyond the `move` table: random combinations of
them found nothing, and each one alone found everything.

A program is wrong when it does not end with status 0: it checks its own
total. A total is lost only when a race goes badly, so each program is also
built with `WTC_CHECK`, under which a queue aborts as soon as a second
thread uses a side its implementation has for one, or a lent element is
still held at the next pop. A thread too many on a side is a wrong verdict
only because the threads of every program overlap: a hand-over from one
thread to the next, ordered by a join, would be harmless and is not among
them.

## Known failures

`known-failures.txt` names the programs whose failure is known, with the
cause. The sweep fails on any other failure, and also on a known one that
passes: a change that closes a cause takes its lines out in the same
commit, so the list always says what is open.

## Adding a program

Add a line to a table, then check that the program is legal: `--tsan` builds
every program with a compiler that knows nothing of WTC and runs it under
ThreadSanitizer, and none may fail. Its threads have to overlap. If the
line stands for a cause that is being closed, put its name in `quick.txt`
too, so that `check-wtc` keeps it closed. The rest of the quick part is a
sample fixed by a seed.

## What it does not cover

Queues the compiler lifts (`--lift`), bounded queues, held mutexes
(`--wtc-batch-locks`), delegation, coroutines (the pinned ClangIR does not
compile them), programs of several files all compiled by `wtc-cc`, and
optimisation levels other than `-O1`. A program it passes is no proof: it
tests one use of each construct, not every one.
