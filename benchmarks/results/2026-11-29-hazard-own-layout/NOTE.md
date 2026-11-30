# hazard-own-layout: code or code layout in W9 shim_mpsc 1:1, 29 November 2026

Class: **timed**.

The second, short timed leg of `runtime: Skip hazard::use for a tied
record` (d0125c2, #75). It compares that version, fix, with vb, which
leaves `pop_one` and `push_one_in` out of line; vb is the version that
was committed (decided 30 Nov), and d0125c2 is not on main. The first
leg of the same day (`../2026-11-29-hazard-own/`) measured W9 split
shim_mpsc (multi-producer single-consumer list) 1:1 at fix/main 0.945
[0.943-0.950]: the fix's runs stayed in the cell's lower mode (about
14.2 Mops/s) for the whole leg, main's and old's in the upper one (about
15.0). The fix's hot consumer path is the same instruction sequence as
main's, inlined into `consume` instead of called as `pop_one`, so the
question was whether the drop comes from the code or from its layout.
This leg builds the same two sources with two layout-changing flags and
one variant that moves the hot path out of line again, and measures them
beside the first leg's binaries.

Decision rule, fixed before the leg: if the same code with a different
layout scatters between the upper and the lower W9 1:1 mode, the drop is
layout and #75 can go in with W9 1:1 recorded as layout-bimodal; if all
the fix's layouts are low while all of main's are high, it is code.

## Setup

Nine arms. The first four are the first leg's binaries, copied (their
checksums match that leg's `binaries.sha256`); the other five were built
by `benchmarks/scripts/progress_rt_leg/build.sh` (unchanged) from clean
`git archive` trees, with 24 jobs, before the leg's marker was set:

| arm | source | flags | what |
|---|---|---|---|
| old | 83270b5 | | the base before the progress series |
| main | 333ce3c | | the fix's parent; origin/main (87dd816) has the same runtime/, shim/ and benchmark sources, it adds only docs and results |
| main-aa | 333ce3c | | a byte copy of main's binaries (A/A) |
| fix | d0125c2 | | #75 |
| fix-jcc | d0125c2 | `-mbranches-within-32B-boundaries` | the fix's code, other layout |
| main-jcc | 333ce3c | `-mbranches-within-32B-boundaries` | main's code, other layout |
| fix-al | d0125c2 | `-falign-loops=64` | the fix's code, other layout |
| main-al | 333ce3c | `-falign-loops=64` | main's code, other layout |
| vb | d0125c2 + `harness/vb.patch` | | the fix without `always_inline` on `pop_one` and `push_one_in` |

The flags reach every compile through `CMAKE_CXX_FLAGS` (checked in each
build's `compile_commands.json`). Every flagged binary differs from its
unflagged one. vb's `w10_ablation` and `w11_pool` are byte-identical to
the fix's (the patch touches only code W9 runs), so in W10 and W11 vb is
a second copy of fix. A rebuild of fix without flags gave byte-identical
binaries, so the build is reproducible. `binaries.sha256` lists all the
checksums.

Cells, with the first leg's parameters (`harness/cells.txt`): W9 split
shim_mpsc 1:1 and 2:1, W11 cell_spmc (single-producer multi-consumer) and
cell_mpmc E64 with one worker, W10 mpmc_cell E64. 20 repetitions. The
optional arm hs was left out: with it the leg would have run about 43
minutes, over the 40 allowed.

## Protocol

The first leg's, unchanged apart from arms, cells and labels
(`harness/chain.sh`, `harness/leg_hazard_own_layout.py`):

- The host was checked first: no other lane's leg marker, no
  `HOST_PAUSE*`, processors 4-27 and 60-83 idle (busy share 0.000 over
  10 s), no compile running, the machine lock free.
- The leg driver (`harness/leg.sh`, the verbatim copy of the runbook's)
  wrote ANNOUNCED and START at 15:09:23 UTC and set the marker and the
  pause file. The command under it waits 15 s before it takes the
  reservation. The first run started at 15:09:44, the last control ended
  at 15:49:38, and the driver removed the marker and wrote END at
  15:49:41.
- A bench reservation of 24 cores in exclusive mode: processors 4-27, their
  Simultaneous Multithreading (SMT) siblings 60-83 offline, governor
  performance, turbo off. The environment check (`log.txt`, first lines)
  passed; every run read 1.90 GHz (1899961 to 1900038 kHz) on the set's
  first processor. Afterwards all 112 processors were online, turbo on
  and the governor back to powersave.
- Every run is a fresh process under the host's exclusive measurement
  lock, pinned with `taskset -c 4-27`. Inside each cell the nine arms are
  rotated by repetition. Two warm-up runs, then three control runs (W1
  shim_generic E64 on old) before the repetitions and three after.
- The disturbance gate: a run whose processors outside 4-27 were busy
  above 0.10 on average over its length is retired.

The driver's END line:

    END hazard-own-layout rc=0; busy mean 0.019; above 0.10 on 4-5

Both processors above 0.10 are inside the reservation.

## Discarded runs

None. 900 measured runs, none failed, none retired by the gate. The
per-run busy share outside the set had a median of 0.0022 and a maximum
of 0.028. In 142 runs a single processor outside the set was above 0.10
for part of the run (the highest at 0.91 over one run), spread over all
nine arms (9 to 21 runs each).

Another lane ran a container of about one second on processors 28-29,
outside the pinned set, at about 15:19 UTC, during repetition 4 (15:17:46
to 15:19:37). All 45 runs of that repetition passed the gate (the
highest busy share outside the set among them 0.014), so none was
discarded.

## A/A

main-aa/main is 1.000 to 1.007 in every cell, and its 95% interval
contains 1 in every cell (W9 1:1 1.001 [0.990-1.012]). vb against fix in
W10 and W11, where the two binaries are identical, is 0.989 to 1.001,
each interval containing 1.

## Ratios

Ratio of medians of 20 runs, with a bootstrap 95% confidence interval
(CI; each arm resampled on its own, 2000 draws), as in the first leg.
**moved**: more than 3% from 1, interval excludes 1, further from 1 than
the cell's A/A. `SUMMARY.md` has each arm's median, interval, range and
coefficient of variation; `summary.csv` the same numbers.

To main:

| cell | old | main-aa (A/A) | fix | fix-jcc | main-jcc | fix-al | main-al | vb |
|---|---|---|---|---|---|---|---|---|
| W9 shim_mpsc 1:1 | 1.022 [1.013-1.029] | 1.001 [0.990-1.012] | 0.951 [0.943-0.957] **moved** | 0.944 [0.936-0.951] **moved** | 1.001 [0.992-1.008] | 0.949 [0.941-0.955] **moved** | 0.981 [0.965-1.006] | 0.983 [0.975-0.992] |
| W9 shim_mpsc 2:1 | 0.970 [0.947-0.984] | 1.000 [0.986-1.014] | 0.986 [0.965-0.998] | 0.971 [0.953-0.985] | 1.005 [0.991-1.021] | 0.962 [0.948-0.981] **moved** | 0.995 [0.983-1.010] | 0.979 [0.963-0.991] |
| W11 cell_spmc E64 w1 | 1.024 [1.022-1.026] | 1.001 [0.999-1.002] | 1.009 [1.006-1.011] | 1.015 [1.012-1.019] | 0.999 [0.997-1.001] | 1.011 [1.008-1.012] | 1.001 [0.998-1.004] | 1.010 [1.008-1.011] |
| W11 cell_mpmc E64 w1 | 1.034 [1.015-1.052] **moved** | 1.006 [0.981-1.022] | 1.024 [1.005-1.044] | 1.016 [1.001-1.030] | 1.013 [0.998-1.029] | 1.016 [1.000-1.041] | 1.011 [0.994-1.025] | 1.023 [1.005-1.043] |
| W10 mpmc_cell E64 | 1.020 [1.007-1.043] | 1.007 [0.980-1.030] | 1.093 [1.075-1.116] **moved** | 0.887 [0.869-0.906] **moved** | 0.881 [0.870-0.906] **moved** | 0.875 [0.840-0.892] **moved** | 0.892 [0.868-0.914] **moved** | 1.081 [1.065-1.117] **moved** |

To old:

| cell | main | fix | fix-jcc | main-jcc | fix-al | main-al | vb |
|---|---|---|---|---|---|---|---|
| W9 shim_mpsc 1:1 | 0.978 [0.972-0.987] | 0.930 [0.929-0.932] **moved** | 0.924 [0.922-0.927] **moved** | 0.980 [0.977-0.981] | 0.928 [0.927-0.930] **moved** | 0.960 [0.947-0.983] **moved** | 0.962 [0.960-0.964] **moved** |
| W9 shim_mpsc 2:1 | 1.031 [1.016-1.056] **moved** | 1.016 [0.997-1.038] | 1.000 [0.981-1.022] | 1.036 [1.021-1.059] **moved** | 0.992 [0.979-1.016] | 1.026 [1.015-1.049] | 1.009 [0.996-1.030] |
| W11 cell_spmc E64 w1 | 0.976 [0.975-0.978] | 0.985 [0.982-0.987] | 0.991 [0.989-0.994] | 0.976 [0.974-0.977] | 0.987 [0.984-0.988] | 0.977 [0.975-0.980] | 0.986 [0.985-0.987] |
| W11 cell_mpmc E64 w1 | 0.967 [0.951-0.983] **moved** | 0.991 [0.972-1.011] | 0.983 [0.967-0.997] | 0.980 [0.962-0.996] | 0.983 [0.966-1.004] | 0.977 [0.961-0.993] | 0.990 [0.970-1.010] |
| W10 mpmc_cell E64 | 0.980 [0.959-0.993] | 1.071 [1.054-1.083] **moved** | 0.869 [0.853-0.879] **moved** | 0.864 [0.853-0.880] **moved** | 0.857 [0.824-0.866] **moved** | 0.874 [0.851-0.889] **moved** | 1.059 [1.045-1.088] **moved** |

The fix against main under the same flags, and vb against fix:

| cell | fix/main | fix-jcc/main-jcc | fix-al/main-al | vb/fix |
|---|---|---|---|---|
| W9 shim_mpsc 1:1 | 0.951 [0.943-0.957] | 0.943 [0.941-0.946] | 0.967 [0.944-0.980] | 1.034 [1.032-1.036] |
| W9 shim_mpsc 2:1 | 0.986 [0.965-0.998] | 0.966 [0.947-0.978] | 0.966 [0.955-0.982] | 0.993 [0.982-1.010] |
| W11 cell_spmc E64 w1 | 1.009 [1.006-1.011] | 1.016 [1.014-1.020] | 1.010 [1.007-1.012] | 1.001 [0.999-1.004] |
| W11 cell_mpmc E64 w1 | 1.024 [1.006-1.044] | 1.003 [0.989-1.015] | 1.006 [0.992-1.030] | 0.999 [0.977-1.019] |
| W10 mpmc_cell E64 | 1.093 [1.074-1.115] | 1.006 [0.981-1.017] | 0.980 [0.943-1.004] | 0.989 [0.976-1.017] |

The first leg is reproduced by its own binaries: fix/main in W9 1:1 0.951
here against 0.945, W10 1.093 against 1.093, W11 cell_spmc w1 1.009
against 1.010, fix/old in cell_spmc w1 0.985 against 0.985.

## W9 shim_mpsc 1:1, run by run

Runs at or above 14.6 Mops/s are counted as the upper mode, the rest as
the lower one (`SUMMARY.md`):

| arm | upper | lower | median | range |
|---|---|---|---|---|
| old | 20 | 0 | 15.30 | 14.97-15.37 |
| main | 16 | 4 | 14.97 | 14.27-15.15 |
| main-aa | 18 | 2 | 14.99 | 14.37-15.15 |
| main-jcc | 19 | 1 | 14.99 | 14.17-15.06 |
| main-al | 12 | 8 | 14.69 | 14.21-15.10 |
| fix | 1 | 19 | 14.24 | 14.12-15.20 |
| fix-jcc | 1 | 19 | 14.13 | 14.03-15.10 |
| fix-al | 1 | 19 | 14.20 | 14.15-15.36 |
| vb | 20 | 0 | 14.71 | 14.67-15.06 |

- All three of the fix's layouts sit in the lower mode from the second
  repetition to the last (57 of 57 runs, 14.03 to 14.59). Their one upper
  run each is repetition 0, the leg's first minute, when all three are
  high together (15.10 to 15.36) and main, main-aa and main-jcc are at
  14.72 to 14.82. The same opening effect shows in the W1 control below.
- main is upper in three layouts of four. main-al scatters: 12 upper and
  8 lower runs, in no fixed order over the leg (low in repetitions 1-4,
  6, 11, 13, 17). main and main-aa drop together in repetitions 3 and 4.
- vb, the fix with `pop_one` and `push_one_in` out of line, is in neither
  mode: 14.88 to 15.06 in repetitions 0-4 and 14.67 to 14.75 from then
  on. It is 1.034 [1.032-1.036] of fix and 0.983 [0.975-0.992] of main.

## What the leg shows

**W9 shim_mpsc 1:1: the leg's answer under the decision rule is code,
not layout.** The rule's layout case needs the fix's code with another
layout to scatter between the modes, and it does not: with
`-mbranches-within-32B-boundaries` and with `-falign-loops=64` the fix
stays in the lower mode exactly as without them (fix-jcc/fix 0.993,
fix-al/fix 0.998). Main's code stays high in three layouts of four. The
rule's code case is not met cleanly either, because main-al scatters
(12 high, 8 low; 0.981 [0.965-1.006] of main): main's code can reach the
lower mode by layout alone, the fix's code did not leave it under any
layout tried. Two flags are not every layout, so this does not exclude
a layout effect the flags do not reach (function order, for one), but
it is the outcome the rule names as code.

vb points the same way: putting `pop_one` and `push_one_in` back out of
line, a code change on that path, lifts the fix from 0.951 to 0.983 of
main and out of the lower mode, without reaching main's upper mode.

**W9 shim_mpsc 2:1.** The fix's layouts are 0.962 to 0.986 of main,
main's 0.995 to 1.005; fix-al/main is marked moved (0.962). Against old
every arm is level or above (0.992 to 1.036).

**W10 mpmc_cell E64: the fix's gain over main is layout.** fix/main is
1.093 without flags, as in the first leg, but 1.006 [0.981-1.017] with
`-mbranches-within-32B-boundaries` and 0.980 [0.943-1.004] with
`-falign-loops=64`. Both flags cost main and the fix 11 to 20% in this
cell (main-jcc/main 0.881, fix-jcc/fix 0.811). The 1.093 should not be
reported as an effect of the fix's code.

**W11 with one worker: the fix's effect holds in every layout.**
cell_spmc w1: the fix is 1.009 to 1.016 of main built with the same flags, main
under the flags 0.999 to 1.001 of main; fix/old 0.985 to 0.991, so the
remaining gap to old is not layout. cell_mpmc w1: fix/main 1.003 to 1.024,
fix/old 0.983 to 0.991, level with old within the intervals except
fix-jcc (0.983 [0.967-0.997]).

## Controls

W1 shim_generic E64 on old, three runs before the repetitions and three
after: start 7.20, 6.67, 5.90 (median 6.671), end 4.47, 4.51, 4.35 (median
4.465), -33.1%, beyond the 5% threshold. It is the opening-minutes
pattern of the first leg (6.397 to 4.348, -32.0%) and of 26 Nov; the
leg's W9 cell has its own sign of the same opening in repetition 0 above.
The drift check over all configurations (each normalised to its first
repetition) reads 1.000 for the first third of the repetitions and 0.995
for the last third.

## Files

- `runs.jsonl`: every run, with the binaries' paths written as $PR72_BIN.
- `log.txt`: the leg's log, with the environment check.
- `SUMMARY.md` and `summary.csv`: written by
  `harness/summarize_hazard_own_layout.py`.
- `meta.json`.
- `binaries.sha256`: the binaries' checksums.
- `harness/`: `chain.sh`, `leg.sh`, `leg_hazard_own_layout.py` (the first
  leg's `leg_hazard_own.py` with its three labels changed),
  `summarize_hazard_own_layout.py`, `cells.txt` and `vb.patch`. The build
  used `benchmarks/scripts/progress_rt_leg/build.sh` as committed, with
  `WB_CXXFLAGS` set to the arm's flags.
