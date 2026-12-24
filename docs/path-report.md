# What a path touches, and who else sees it

Someone who shortens a latency path moves work off it, or merges two
threads into one. Either is safe only if no other thread can tell.
`--report-path` lists what has to be looked at:

```sh
wtc-cc --report-path hft::TradingEngine::process_tick engine.cpp ... -o engine
```

```
session_manager.h:32:40: remark: wtc: path: hft::SessionManager::no_tick_alerted_ written here: of the others only main's thread names it
session_manager.cpp:73:5: note: written by hft::SessionManager::apply_monitoring_config, reached from main
risk_manager.cpp:573:47: remark: wtc: path: hft::RiskManager::order_rate_timestamps_ written here: other threads' code writes it
risk_manager.cpp:314:30: note: read by hft::RiskManager::check_order, reached from hft::TradingEngine::send_order and 5 more
```

The code does not change. The path is the function named and all it may
call: every override of a virtual call, and through a pointer or a
`std::function` every function of that type whose address the program
takes. The answers:

| Answer | Meaning |
|---|---|
| no other thread's code names it | the path's thread alone |
| other threads' code only reads it | and the path does not write it |
| only main's thread names it | at the start, at the end or in between: the report cannot tell |
| its address is kept | stored in an object, a lambda's capture say, and may be used where the field is not named |
| other threads' code reads, writes it | the functions, and a thread's entry point each is reached from |

## What it does not say

- **It speaks of fields, not objects.** Two objects of one class are one
  to it, so it may name a thread that only touches the other object.
- **It is no proof.** Not followed: a field reached through a pointer
  someone else was handed, a pointer of another type, a call through a
  pointer to a member function, and code the module does not have, a
  linked file's or a library's.
- **An entry point is taken for one thread.** What a loop starts several
  times runs beside itself, and the report does not say so.
- Locks are not read. A field all threads touch under one mutex is listed
  as shared.
- Classes the program copies (an order, a tick) are not followed by field;
  the field that holds them stands for them. Where one is shared with no
  field holding it, in `main`'s frame say, no field shows it: the report
  names the classes both sides reach by reference, for someone to look.
- A call through a pointer reaches by type: two `std::function`s of one
  signature are one to it, so a thread that calls the other is named too.

## Checked against readings by hand

Both on 25 December 2026, both by reading the code, neither by running it.

**`HFT_exchange_simulator`** at 47e19b6, the whole program, the path of
its matching thread. A second reader listed the fields from the source
without seeing the report: 101 of them, 23 in classes the report counts as
copied values. Of the other 78:

| | |
|---|---|
| the same answer | 61 |
| the report's is the more cautious | 17 |
| the report's is the less cautious, or the field is missing | 0 |

Most of the more cautious ones come from two `std::function`s of one
type, called by different threads. The reader left out what the pass leaves out, copied
classes and locals, so the table could not show a miss there;
`test/Transforms/PathReport/not_by_name.cpp` holds four that were found by
looking for them.

All 21 fields the reader found shared with another thread are among the
61. The first version of the pass missed three of them: it did not follow
`std::function`, and all the accounting of trades hangs on one. That is
why it does now. It takes 2 s.

**`hft_framework`** at 330a46e, 33 files with its web server and a test
harness in place of the exchange's library. Eleven pieces of state on the
path had been classified by hand before the pass was written. The report
gives the same answer for seven. For three it is more cautious: it names
the harness, which does read them, where the hand table left the harness
out. One was not compared, the table asks something else of it. The same
person made and judged this comparison. It takes 6 s.

Asked per object instead (`PointsTo.h`), the same question did not finish
in nine minutes on that program, which is why the unit is a field.
