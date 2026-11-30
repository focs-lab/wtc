#!/usr/bin/env bash
# leg.sh <name> <expected-minutes> "<what, where>" -- <command...>
set -u
NAME=${1:?}; MIN=${2:?}; WHAT=${3:?}; shift 3; [ "${1:-}" = -- ] && shift
D=${LEG_DIR:?}; HOST=${LEG_HOST:-$(hostname -s)}; LANE=${LEG_LANE:?}
LOG=$D/${HOST^^}_LEG.log MARK=$D/${HOST^^}_LEG PAUSE=$D/HOST_PAUSE.$LANE
ts() { date '+%F %T'; }
[ -e "$MARK" ] && { echo "refused: $(cat "$MARK")" >&2; exit 3; }
for f in "$D"/HOST_PAUSE "$D"/HOST_PAUSE.*; do
  [ -e "$f" ] && [ "$f" != "$PAUSE" ] && { echo "refused: $f exists" >&2; exit 3; }
done
STAT0=$(mktemp); grep '^cpu[0-9]' /proc/stat > "$STAT0"
end=$(date -d "+$MIN min" '+%H:%M')
echo "[$(ts)] $HOST ($LANE): ANNOUNCED $NAME: $WHAT, expected end $end" >> "$LOG"
echo "$LANE $NAME: $WHAT; started $(ts), expected end $end" > "$MARK"; touch "$PAUSE"
echo "[$(ts)] $HOST ($LANE): START $NAME" >> "$LOG"
busy() { grep '^cpu[0-9]' /proc/stat | python3 -c '
import sys
before = {l.split()[0]: list(map(int, l.split()[1:])) for l in open(sys.argv[1])}
share = {}
for l in sys.stdin:
    f = l.split(); b = before.get(f[0])
    if not b: continue
    d = [x - y for x, y in zip(map(int, f[1:]), b)]; t = sum(d)
    share[int(f[0][3:])] = (t - d[3] - d[4]) / t if t else 0.0
runs = []
for c in sorted(c for c, s in share.items() if s > 0.10):
    if runs and c == runs[-1][1] + 1: runs[-1][1] = c
    else: runs.append([c, c])
hot = ",".join(f"{a}-{b}" if a != b else f"{a}" for a, b in runs) or "none"
print(f"busy mean {sum(share.values()) / len(share):.3f}; above 0.10 on {hot}")' "$STAT0"; }
cleanup() { rc=$?; b=$(busy 2>/dev/null || echo "busy unknown"); rm -f "$MARK" "$PAUSE" "$STAT0"
  echo "[$(ts)] $HOST ($LANE): END $NAME rc=$rc; $b" >> "$LOG"; }
trap cleanup EXIT; trap 'exit 130' INT TERM HUP
"$@"
