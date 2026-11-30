#!/usr/bin/env bash
# Copy of the script the leg ran, with the host's leg directory written as
# $LEG_DIR.
# The timed leg of #75 (runtime-hazard-own, d0125c2) on focs, after
# chain_pr72.sh of benchmarks/scripts/progress_rt_leg/: announced through the
# leg driver of runbook 07 (leg.sh, the verbatim copy), run inside a bench
# reservation of 24 cores (processors 4-27, SMT siblings 60-83 offline,
# governor performance, turbo off, 1.90 GHz).
#   chain.sh <reps> <expected-minutes>
# Arms: old 83270b5, main 333ce3c, main-aa (a copy of main's binaries),
# fix d0125c2; the first (old) also runs the warm-up and the controls.
# Paths: $LEG75 (this leg's working directory: harness/, bin/, timed/),
# $WTC_PR (the worktree at the measured commit).
set -u
REPS=${1:?reps}; MIN=${2:?minutes}
L=$LEG75
DRIVER=$L/harness/leg.sh
IN=$WTC_PR/benchmarks/scripts/in_bench.py
export LEG_DIR=$LEG_DIR LEG_HOST=focs LEG_LANE=wtc
D=$(date -u +%F)
P=$HOME/bin:/usr/local/bin:/usr/bin:/bin
name=hazard-own
what="#75 hazard-own leg (W1, W9 shim_mpsc, W10, W11 cell_spmc and cell_mpmc w1 and w4: old 83270b5, main 333ce3c, an A/A of main, #75 d0125c2; $REPS reps) in a bench reservation of 24 cores 4-27, siblings 60-83 offline; nothing compiles on focs until END"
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
  PR72_BIN=$L/bin "PR72_ARMS=old main main-aa fix" "PR72_KEYS=$(cat $L/harness/cells.txt)" PR72_SET=4-27 \
  PR72_CHECK_ENV=$WTC_PR/benchmarks/scripts/check_env.sh \
  python3 -I "$L/harness/leg_hazard_own.py" "$O" "$REPS" timed > "$L/timed/$name.bench.out" 2>&1
rc=$?
echo "[$(date -u +%FT%TZ)] chain: $name rc=$rc; $(grep " END $name " $LEG_DIR/FOCS_LEG.log | tail -1)"
exit $rc
