# hazard-own: the tied-record fix against main and the old base, 29 November 2026

Class: **timed**.

The timed leg of `runtime: Skip hazard::use for a tied record` (d0125c2,
the head of the runtime-hazard-own branch then), which is meant to undo
the one-worker pool regression that the 26 November leg
(`../2026-11-26-progress-rt/`) measured: W11 cell_spmc E64 with one
worker at 0.975 [0.971-0.978] and cell_mpmc E64 with one worker at 0.970
[0.935-0.987] of the runtime before the progress series (83270b5).

Every number here is for d0125c2, the full fix, with `pop_one` and
`push_one_in` inlined. That version is not on main: what was committed
(decided 30 Nov) is vb, which leaves those two out of line, after
`../2026-11-29-hazard-own-layout/` traced this leg's W9 shim_mpsc 1:1
drop to them. That leg compares fix and vb.

## Setup

Four arms, each built by `benchmarks/scripts/progress_rt_leg/build.sh`
(unchanged) from a clean `git archive` of its commit, with 12 jobs, before
the leg's marker was set:

| arm | commit | what |
|---|---|---|
| old | 83270b5 | the base of the 26 Nov leg (that leg's "main"); its binaries are byte-identical to that leg's build |
| main | 333ce3c | origin/main, the fix's parent |
| main-aa | 333ce3c | a copy of main's binaries, byte-identical (A/A, the same code measured twice) |
| fix | d0125c2 | main plus the fix |

`binaries.sha256` lists the binaries' checksums.

Cells: the 26 Nov leg's harness with the same parameters (`harness/cells.txt`):
W1 shim_generic, shim_generic_move and shim_spsc E64; W10 mpmc_cell and
spsc_cell E64; W9 split shim_mpsc (multi-producer single-consumer list)
1:1, 2:1, 4:1 and 8:1; W11 cell_mpmc and cell_spmc (single-producer
multi-consumer) E64 with 1 and 4 workers. That is the 26 Nov leg's W1,
W9 shim_mpsc, W10 and W11 cells plus W11 cell_spmc with 4 workers, whose
parameters are defined in the same harness. 20 repetitions, against 10
on 26 Nov.

## Protocol

As on 26 Nov (`harness/chain.sh`, after `chain_pr72.sh`):

- The chain waited for no compile on the host, then announced the leg
  through the host's leg driver (`harness/leg.sh`, the verbatim copy of
  the driver in the host's runbook), which set the lane marker and the
  pause file and wrote ANNOUNCED and START at 02:30:40 UTC. The command
  under the driver waits 15 s before it takes the reservation, so the
  marker was up 15 s before the first run. The first run started at
  02:30:58, the last control ended at 03:09:56, and the driver removed the
  marker and wrote END at 03:09:59.
- A bench reservation of 24 cores in exclusive mode: processors 4-27, their
  Simultaneous Multithreading (SMT) siblings 60-83 offline, governor
  performance, turbo off. The environment check (`log.txt`, first lines)
  passed; every run read 1.90 GHz (1899961 to 1900038 kHz) on the set's
  first processor, and the binaries' own before and after readings agree.
- `harness/leg_hazard_own.py` is `leg_pr72.py` with three labels changed
  (the runs' leg field, the lock's reason, the log's first line). Every run
  is a fresh process under the host's exclusive measurement lock, pinned
  with `taskset -c 4-27`. Inside each cell the four arms are rotated by
  repetition, so each arm is first, second, third and fourth equally often.
  Two warm-up runs, then three control runs (W1 shim_generic E64 on old)
  before the repetitions and three after.
- The disturbance gate: each run records the mean busy share of the online
  processors outside 4-27 over its own length; a run above 0.10 is retired.

The driver's END line:

    END hazard-own rc=0; busy mean 0.025; above 0.10 on 4-8

All the processors above 0.10 are inside the reservation, as on 26 Nov
(4-8 there too).

## Discarded runs

None. 1040 measured runs, none failed, none retired by the gate. The
per-run busy share outside the set had a median of 0.0028 and a maximum
of 0.045. In 217 runs a single processor outside the set was above 0.10
for part of the run (the highest at 0.68 over one run). That happened in
every arm alike, and the mean over the processors outside the set stayed
under 0.05.

One run is far off its cell and was kept: W1 shim_generic E64, fix,
repetition 3, 13.45 Mops/s (the cell's other runs are 4.15 to 6.89). The
tables use medians, which it does not move. This cell is bimodal in every
arm (see Controls).

## A/A

main-aa/main is between 0.981 and 1.013 in every cell, and its 95%
interval contains 1 in every cell. W1 shim_generic E64 (0.981
[0.955-1.025]) and shim_generic_move E64 (1.013 [0.990-1.033]) are the
widest. In the W11 cells the A/A is 0.993 to 1.006.

## Ratios

Ratio of medians of 20 runs, with a bootstrap 95% confidence interval
(CI; each arm resampled on its own, 2000 draws), as on 26 Nov. A ratio
is marked **moved** when it is more than 3% from 1, its interval excludes
1 and it is further from 1 than the cell's A/A. `SUMMARY.md` has each
arm's median, interval, range and coefficient of variation (CV);
`summary.csv` has the same numbers.

| cell | A/A main-aa/main | fix/main | fix/old | main/old |
|---|---|---|---|---|
| W1 shim_generic E64 | 0.981 [0.955-1.025] | 0.968 [0.938-1.018] | 0.975 [0.943-1.012] | 1.007 [0.953-1.040] |
| W1 shim_generic_move E64 | 1.013 [0.990-1.033] | 0.997 [0.967-1.021] | 0.993 [0.963-1.017] | 0.996 [0.979-1.009] |
| W1 shim_spsc E64 | 1.003 [0.996-1.009] | 1.013 [1.000-1.018] | 1.081 [1.067-1.087] **moved** | 1.067 [1.063-1.073] **moved** |
| W10 mpmc_cell E64 | 1.006 [0.970-1.033] | 1.093 [1.063-1.121] **moved** | 1.059 [1.035-1.080] **moved** | 0.969 [0.943-0.995] **moved** |
| W10 spsc_cell E64 | 0.993 [0.982-1.007] | 0.995 [0.978-1.008] | 0.983 [0.966-0.992] | 0.987 [0.979-0.996] |
| W9 split shim_mpsc 1:1 | 1.001 [0.994-1.006] | 0.945 [0.943-0.950] **moved** | 0.931 [0.930-0.932] **moved** | 0.985 [0.980-0.988] |
| W9 split shim_mpsc 2:1 | 1.001 [0.978-1.016] | 0.969 [0.957-0.984] **moved** | 0.993 [0.979-1.005] | 1.025 [1.012-1.034] |
| W9 split shim_mpsc 4:1 | 1.001 [0.990-1.007] | 0.995 [0.984-1.005] | 0.986 [0.975-0.998] | 0.991 [0.984-0.999] |
| W9 split shim_mpsc 8:1 | 0.999 [0.985-1.011] | 1.000 [0.989-1.011] | 0.999 [0.988-1.016] | 0.999 [0.987-1.017] |
| W11 cell_mpmc E64 w1 | 1.006 [0.986-1.025] | 1.023 [1.007-1.042] | 0.988 [0.971-1.018] | 0.966 [0.949-0.993] **moved** |
| W11 cell_mpmc E64 w4 | 0.998 [0.995-1.003] | 0.998 [0.991-1.003] | 0.989 [0.983-0.993] | 0.991 [0.987-0.996] |
| W11 cell_spmc E64 w1 | 1.000 [0.998-1.002] | 1.010 [1.006-1.012] | 0.985 [0.982-0.987] | 0.976 [0.974-0.978] |
| W11 cell_spmc E64 w4 | 0.993 [0.982-1.009] | 0.991 [0.980-1.005] | 0.998 [0.988-1.009] | 1.008 [0.993-1.019] |

The 26 Nov leg is reproduced where the code is the same. main/old for
cell_spmc w1 is 0.976 [0.974-0.978] here, against that leg's 0.975
[0.971-0.978]. For cell_mpmc w1 it is 0.966 [0.949-0.993], against
0.970 [0.935-0.987]. For W1 shim_spsc it is 1.067, against 1.077. The
old arm's medians are within 1% of that leg's main in those cells (38.900
against 38.977 M tasks/s in cell_spmc w1).

## What the leg shows

**The one-worker cells.** The fix recovers part of the regression and
leaves part of it:

- W11 cell_spmc E64 w1: fix/main 1.010 [1.006-1.012] and fix/old 0.985
  [0.982-0.987]. That is from 0.976 to 0.985 of old, which recovers a
  little over a third of the loss. The interval excludes 1. In every one of the 20
  repetitions fix is below old (per repetition fix/old ranges from 0.978
  to 0.994) and above main (fix/main from 1.002 to 1.018). The fix's runs
  (38.13 to 38.53) lie between main's (37.84 to 38.15) and old's (38.72
  to 39.07).
- W11 cell_mpmc E64 w1: fix/main 1.023 [1.007-1.042] and fix/old 0.988
  [0.971-1.018]. The interval contains 1, so this cell is level with old
  within what the leg can resolve (about 2 to 3%).

**The other cells, fix against main.**

- W11 with 4 workers: level. cell_mpmc w4 is 0.998 [0.991-1.003] and
  cell_spmc w4 is 0.991 [0.980-1.005].
- W1: level. shim_generic is 0.968 [0.938-1.018], a bimodal cell whose
  interval contains 1. shim_generic_move is 0.997 [0.967-1.021] and
  shim_spsc is 1.013 [1.000-1.018].
- W10: spsc_cell is level at 0.995 [0.978-1.008]. mpmc_cell is faster,
  1.093 [1.063-1.121], which is also 1.059 [1.035-1.080] of old.
- W9 shim_mpsc 4:1 and 8:1: level, at 0.995 and 1.000.
- **W9 split shim_mpsc 1:1 is slower: fix/main 0.945 [0.943-0.950] and
  fix/old 0.931 [0.930-0.932].** In all 20 repetitions the fix's runs
  (14.18 to 14.28 Mops/s) lie below every run of old (15.13 to 15.36),
  main (14.78 to 15.12) and main-aa (14.55 to 15.18). Per repetition,
  fix/main ranges from 0.940 to 0.962. The 26 Nov leg saw this cell in two
  modes, 14.2 to 14.4 and 14.9 to 15.3, in step in every arm. Here old and
  main stay in the upper mode and the fix stays in the lower one for the
  whole leg. This leg does not show whether the fix's code or its code
  layout puts it there. The fix changes segment_queue's consume, which the
  shim's mpsc list runs through, so the W9 binary is not the same code.
- W9 split shim_mpsc 2:1: fix/main 0.969 [0.957-0.984], marked moved. But
  main is above old here (1.025 [1.012-1.034]), and fix/old is 0.993
  [0.979-1.005]. The fix is level with old in this cell.

In short: cell_mpmc w1 comes back to old within its interval. cell_spmc
w1 does not fully come back: it is 0.985 [0.982-0.987] of old, up from
0.976. W1, W10, W11 with 4 workers and W9 shim_mpsc 2:1 to 8:1 do not
regress against main or old. W9 shim_mpsc 1:1 regresses by 5.5% against
main, consistently in every repetition.

## Controls

W1 shim_generic E64 on old, three runs before the repetitions and three
after: start 6.40, 7.30, 6.26 (median 6.397), end 4.78, 4.35, 4.28 (median
4.348), -32.0%. That is beyond the 5% threshold, and it is the same
pattern as on 26 Nov (6.391 down to 4.425, -30.8%). The cell's first
repetition is high in all four arms too (6.19 to 6.89, against 4.15 to
5.69 from the second repetition on, apart from the one outlier above).
The end controls match the cell's median on old (4.442). So the drop
comes from the leg's opening minutes, not from drift over the leg. The
drift check over all configurations (each normalised to its first
repetition) reads 1.000 for the first third of the repetitions and 0.995
for the last third.

## Files

- `runs.jsonl`: every run, with the binaries' paths written as $PR72_BIN.
- `log.txt`: the leg's log, with the environment check.
- `SUMMARY.md` and `summary.csv`: written by `harness/summarize_hazard_own.py`.
- `meta.json`.
- `binaries.sha256`: the binaries' checksums.
- `harness/`: `chain.sh`, `leg.sh`, `leg_hazard_own.py`,
  `summarize_hazard_own.py` and `cells.txt`. The build used
  `benchmarks/scripts/progress_rt_leg/build.sh` as committed.
