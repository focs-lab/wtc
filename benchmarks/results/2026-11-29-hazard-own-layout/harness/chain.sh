#!/usr/bin/env bash
# The second, layout leg of #75 (runtime-hazard-own, d0125c2) on focs: the
# 29 Nov hazard-own leg's chain.sh with its arms, cells and labels changed.
# Announced through the leg driver of runbook 07 (leg.sh, the verbatim copy),
# run inside a bench reservation of 24 cores (processors 4-27, SMT siblings
# 60-83 offline, governor performance, turbo off, 1.90 GHz).
#   chain.sh <reps> <expected-minutes>
# Arms: old 83270b5, main 333ce3c, main-aa (a copy of main's binaries), fix
# d0125c2 (the four are the 29 Nov leg's binaries), fix-jcc and main-jcc
# (-mbranches-within-32B-boundaries), fix-al and main-al (-falign-loops=64),
# vb (fix without always_inline on pop_one and push_one_in); the first (old)
# also runs the warm-up and the controls.
# Paths: $LEG75 (this leg's working directory: harness/, bin/, timed/),
# $WTC_PR (the worktree at the measured commit), $LEG_DIR (the host's leg
# directory).
set -u
REPS=${1:?reps}; MIN=${2:?minutes}
L=$LEG75
DRIVER=$L/harness/leg.sh
IN=$WTC_PR/benchmarks/scripts/in_bench.py
export LEG_DIR=$LEG_DIR LEG_HOST=focs LEG_LANE=wtc
D=$(date -u +%F)
P=$HOME/bin:/usr/local/bin:/usr/bin:/bin
name=hazard-own-layout
arms="old main main-aa fix fix-jcc main-jcc fix-al main-al vb"
what="#75 layout leg (W9 shim_mpsc 1:1 and 2:1, W10 mpmc_cell, W11 cell_spmc and cell_mpmc w1: old 83270b5, main 333ce3c, an A/A of main, #75 d0125c2, fix and main with -mbranches-within-32B-boundaries and with -falign-loops=64, vb; $REPS reps) in a bench reservation of 24 cores 4-27, siblings 60-83 offline; nothing compiles on focs until END"
O=$L/timed/$D-$name
[ -e "$O" ] && mv "$O" "$O.bak-$(date -u +%H%M%S)"
mkdir -p "$L/timed"
# No compile anywhere on the host before START: wait while one runs. Defunct
# processes and make processes more than a day old are not compiles.
compiles() { ps -eo pid=,stat=,etimes=,comm= | awk '$2 !~ /^Z/ && $3 < 86400 && $4 ~ /^(cc1plus|cc1|clang|clang\+\+|clang-[0-9]+|ninja|make|ld|lld)$/'; }
while [ -n "$(compiles)" ]; do echo "[$(date -u +%FT%TZ)] chain: a compile is running, waiting"; compiles; sleep 60; done
echo "[$(date -u +%FT%TZ)] chain: $name -> $O"
# The marker is up 15 s before the reservation is taken and the first run starts.
"$DRIVER" "$name" "$MIN" "$what" -- bash -c 'sleep 15; exec "$@"' quiet-gate python3 "$IN" -c 24 -m 32G -e -- env PATH=$P \
  PR72_BIN=$L/bin "PR72_ARMS=$arms" "PR72_KEYS=$(cat $L/harness/cells.txt)" PR72_SET=4-27 \
  PR72_CHECK_ENV=$WTC_PR/benchmarks/scripts/check_env.sh \
  python3 -I "$L/harness/leg_hazard_own_layout.py" "$O" "$REPS" timed > "$L/timed/$name.bench.out" 2>&1
rc=$?
echo "[$(date -u +%FT%TZ)] chain: $name rc=$rc; $(grep " END $name " $LEG_DIR/FOCS_LEG.log | tail -1)"
exit $rc
