#!/usr/bin/env bash
# Model-checks the runtime's queues with GenMC under RC11: every
# configuration of the models in this directory, and then the deliberate
# bugs each must catch (the configurations that can fail). Run where GenMC
# is installed:
#
#   GENMC=/path/to/genmc runtime/test/model/run.sh [config...]
#
# GENMC_THREADS (default 1) explores with that many threads; GENMC_TIMEOUT
# (seconds, default 3600) gives up on a configuration after that long and
# says so, which the wait-free ring's larger configurations may need.
#
# GenMC 0.20 or later (it needs LLVM 19 or later). scq_model checks the
# lock-free ring and the queue over it, wcq_model the wait-free ring's slow
# path and helping on 32-bit halves (it says why). Every loop is unrolled
# to a bound; an execution that would go past it is counted as blocked and
# not explored. The bound must exceed the rings' entries, which the
# constructors' loops walk: 2n + 1 for a ring of n indices.
#
# The other models (header_configs) include the runtime's headers as they
# are, from a copy in which only the waits' lengths in pause instructions
# are cut to one, so that a wait is not the whole of an unrolled execution;
# genmc_env.hpp and stub/ stand in for the platform. Their deliberate bugs
# (header_mutants) are substitutions made in the copy, each of which must
# change it.
set -u
here=$(cd "$(dirname "$0")" && pwd)
genmc=${GENMC:-genmc}
rc=0

# file:config:unroll-bound
configs="scq_model:ring_pair:5 scq_model:ring_fifo:5 scq_model:ring_empty:5 scq_model:ring_wrap:5
         scq_model:queue_plain:5 scq_model:queue_exact:5 scq_model:queue_mpsc:9
         wcq_model:wcq_empty:6 wcq_model:wcq_enq2:6 wcq_model:wcq_enqdeq:6 wcq_model:wcq_fifo:6
         wcq_model:wcq_pair:6 wcq_model:wcq_wrap:6"
# mutant:file:config: the configuration that must report the bug
mutants="1:scq_model:ring_pair 1:scq_model:ring_fifo 1:scq_model:queue_plain 2:scq_model:ring_pair
         3:wcq_model:wcq_enqdeq"

# file:config:unroll-bound
header_configs="segment_model:segment_one_retire:14 segment_model:segment_one_empty:14
                segment_model:segment_many_retire:14 segment_model:segment_many_empty:14
                segment_model:segment_many_pops:14 segment_model:segment_many_share:14
                segment_model:segment_jiffy_retire:14 segment_model:segment_jiffy_empty:14
                segment_model:segment_jiffy_mark:14
                segment_model:spmc_empty:14 segment_model:spmc_retire:14
                hazard_model:hazard_one:14 hazard_model:hazard_two:14
                hazard_model:hazard_mark:14 hazard_model:hazard_handover:14
                spsc_model:spsc_fifo:8 spsc_model:spsc_reuse:8 spsc_model:spsc_insert:10
                spsc_model:spsc_borrow:8
                bounded_model:bounded_spsc:6 bounded_model:bounded_settled:6
                bounded_model:bounded_full:6 bounded_model:bounded_room:6
                bounded_model:bounded_empty:6
                bounded_model:bounded_packed:6
                waiter_model:waiter_one:6 waiter_model:waiter_step:6 waiter_model:waiter_two:6"
# name|header|substitution (perl, over the whole file)|file:config:unroll-bound
header_mutants=(
  # The tail moved by a push with a release: the consumer's retire can then
  # miss the slot of a push that still read the segment from the tail.
  'push_tail_release|segment_queue.hpp|s/(tail_\.compare_exchange_strong\(t, (?:fresh|next), std::memory_order_)seq_cst(\);\n +(?:k \+= m|\}))/$1release, std::memory_order_relaxed$2/g|segment_model:segment_one_retire:14'
  # A cell marked full before its element is seen written.
  'full_relaxed|segment_queue.hpp|s/(state\[j\]\.store\(kFull, std::memory_order_)release/$1relaxed/|segment_model:segment_one_empty:14'
  # A segment retired while the tail still names it.
  'retire_at_tail|segment_queue.hpp|s/(segment\* t = s;\n +)tail_\.compare_exchange_strong\(t, next, std::memory_order_seq_cst\);/$1(void)t;/|segment_model:segment_one_retire:14'
  # A scan that does not honour a queue's mark.
  'mark_no_count|hazard.hpp|s/n->hp_seq > since/false/|segment_model:segment_jiffy_mark:14'
  # The spmc producer publishes a cell before its element is seen written,
  # and a consumer reads its segment without a slot.
  'spmc_relaxed|spmc_queue.hpp|s/(enq\.store\(filled_, std::memory_order_)release/$1relaxed/g|segment_model:spmc_empty:14'
  'spmc_no_slot|spmc_queue.hpp|s/return hazard::protect\(hp, kHead, head_\)/return head_.load(std::memory_order_seq_cst)/|segment_model:spmc_retire:14'
  # A slot published, or read by a scan, without sequential consistency; a
  # slot cleared, or a record given back, without release.
  'slot_release|hazard.hpp|s/(slot\[i\]\.store\(p, std::memory_order_)seq_cst/$1release/g|hazard_model:hazard_one:14'
  'scan_acquire|hazard.hpp|s/(p = r\.slot\[i\]\.load\(std::memory_order_)seq_cst/$1acquire/|hazard_model:hazard_one:14'
  'mark_release|hazard.hpp|s/(store\(hold_mark\(domain\), std::memory_order_)seq_cst/$1release/|hazard_model:hazard_mark:14'
  'clear_relaxed|hazard.hpp|s/(void clear.*?store\(nullptr, std::memory_order_)release/$1relaxed/|hazard_model:hazard_one:14'
  'record_relaxed|hazard.hpp|s/(active\.store\(false, std::memory_order_)release/$1relaxed/g|hazard_model:hazard_handover:14'
  # The ring: a count published relaxed; a block announced as left before
  # its next pointer is read.
  'spsc_relaxed|spsc_ring.hpp|s/(push_pub_\.store\(p_\.count, std::memory_order_)release/$1relaxed/g|spsc_model:spsc_fifo:8'
  'spsc_left_early|spsc_ring.hpp|s/(      c_\.blk = c_\.blk->next.*?\n.*?\n)(      pop_pub_\.store.*?\n)/$2$1/|spsc_model:spsc_insert:10'
  # The bounded ring: refused on a tail and a head that never were
  # together; an element handed over before it is seen written.
  'bounded_two_reads|bounded_ring.hpp|s/if \(tail_\.load\(std::memory_order_seq_cst\) != t\) continue;//|bounded_model:bounded_room:6'
  'bounded_relaxed|bounded_ring.hpp|s/(seq\.store\(t \+ 1, std::memory_order_)release/$1relaxed/|bounded_model:bounded_spsc:6'
  # The eventcount without one of its two fences.
  'notify_no_fence|waiter.hpp|s/fence\(\);(\n +if \(waiters_)/$1/g|waiter_model:waiter_one:6'
  'prepare_no_fence|waiter.hpp|s/fence\(\);(\n +return epoch_)/$1/|waiter_model:waiter_one:6'
)

copy=$(mktemp -d)
trap 'rm -rf "$copy"' EXIT
fresh_copy() {
  cp "$here"/../../*.hpp "$copy"/
  perl -0pi -e 's/(kPatience = )64/${1}1/; s/(kOnePatience = )4/${1}1/; s/spin < 64/spin < 1/' "$copy/segment_queue.hpp"
  # waiter_model.cpp makes syscall a macro.
  perl -pi -e 's/^extern "C" long syscall.*//' "$copy/waiter.hpp"
}

run() {  # file config unroll extra...
  local file=$1 config=$2 unroll=$3; shift 3
  local start=$(date +%s)
  local out
  out=$(timeout "${GENMC_TIMEOUT:-3600}" "$genmc" --rc11 --disable-estimation --nthreads="${GENMC_THREADS:-1}" \
        --unroll="$unroll" -- -std=c++17 \
        -DCONFIG="$config" "$@" -I"$here/../.." "$here/$file" 2>&1)
  local status=$?
  local runs=$(echo "$out" | sed -n 's/^Number of complete executions explored: //p')
  local blocked=$(echo "$out" | sed -n 's/^Number of blocked executions seen: //p')
  echo "$status|${runs:-0}|${blocked:-0}|$(( $(date +%s) - start ))|$(echo "$out" | grep -m1 -E '^Error|INTERNAL|error:')"
}
run_header() {  # file config unroll: on the copy of the headers
  run "$1" "$2" "$3" -fno-exceptions -I"$here/stub" -I"$copy" -I"$here"
}

want=${*:-}
report() {  # config unroll result
  local status runs blocked secs err
  IFS='|' read -r status runs blocked secs err <<< "$3"
  if [ "$status" = 0 ]; then
    printf '%-20s ok      %8s executions, %6s blocked, unroll %s, %4s s\n' "$1" "$runs" "$blocked" "$2" "$secs"
  elif [ "$status" = 124 ]; then
    printf '%-20s timeout after %s s: no error in what was explored, not complete\n' "$1" "$secs"
  else
    printf '%-20s FAILED  %s\n' "$1" "$err"; rc=1
  fi
}
report_mutant() {  # mutant config result
  local status runs blocked secs err
  IFS='|' read -r status runs blocked secs err <<< "$3"
  if [ "$status" = 42 ]; then
    printf 'mutant %-22s %-20s caught  (%s)\n' "$1" "$2" "$err"
  else
    printf 'mutant %-22s %-20s MISSED  (status %s)\n' "$1" "$2" "$status"; rc=1
  fi
}
wanted() { [ -z "$want" ] || echo " $want " | grep -q " $1 "; }

for c in $configs; do
  IFS=: read -r file name unroll <<< "$c"
  wanted "$name" && report "$name" "$unroll" "$(run "$file.cpp" "$name" "$unroll")"
done
fresh_copy
for c in $header_configs; do
  IFS=: read -r file name unroll <<< "$c"
  wanted "$name" && report "$name" "$unroll" "$(run_header "$file.cpp" "$name" "$unroll")"
done
if [ -z "$want" ]; then
  for m in $mutants; do
    IFS=: read -r mut file name <<< "$m"
    report_mutant "$mut" "$name" "$(run "$file.cpp" "$name" 6 -DWTC_TEST_RING_MUTANT="$mut")"
  done
fi
# With arguments, the header mutants named, or whose configuration is.
for m in "${header_mutants[@]}"; do
  mut=${m%%|*}; m=${m#*|}; header=${m%%|*}; m=${m#*|}
  IFS=: read -r file name unroll <<< "${m##*|}"
  wanted "$mut" || wanted "$name" || continue
  fresh_copy
  before=$(cksum < "$copy/$header")
  perl -0pi -e "${m%|*}" "$copy/$header"
  if [ "$before" = "$(cksum < "$copy/$header")" ]; then
    printf 'mutant %-22s did not apply to %s\n' "$mut" "$header"; rc=1
    continue
  fi
  report_mutant "$mut" "$name" "$(run_header "$file.cpp" "$name" "$unroll")"
done
exit $rc
