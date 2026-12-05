#!/bin/bash
# longscript.sh <tree> <out.csv> <reps> <writes>...: one EVAL overwriting <writes> existing keys while a hybrid save
# runs (5M keys of 64 B), in wait mode and in overlay mode, the order alternating between repetitions.
# One CSV row per save. Env: SERVER_CPUS.
# Needs the tree Run 167 measured (the hybrid-snapshot-window-wait switch, removed since): see RESULTS.md, Run 167.
T=$1; OUT=$2; REPS=$3; shift 3; WRITES="$*"
S=$T/src/redis-server; C="$T/src/redis-cli -p 7710"
SERVER_CPUS=${SERVER_CPUS:-0-3,8-11}
D=/dev/shm/longscript; mkdir -p $D
[ -s $OUT ] || echo "config,writes,rep,save_ms,status,script_ms,stalls,stall_ms,sections,sec_max_us,queued_peak,pullbacks,waits,wait_us,wait_max_us,overlay_buckets,overlay_clones,dbsize" > $OUT
st() { echo "$1" | grep -E "^[a-z_]*$2:" | head -n 1 | cut -d: -f2; }
one() {  # one <wait|overlay> <rep>
  local mode=yes; [ $1 = overlay ] && mode=no
  $C shutdown nosave > /dev/null 2>&1; sleep 0.5
  taskset -c $SERVER_CPUS $S --port 7710 --bind 127.0.0.1 --save "" --appendonly no --daemonize yes --dir $D \
    --dbfilename ls.rdb --logfile $D/ls.log --enable-debug-command yes --hybrid-snapshot yes --hybrid-snapshot-window-wait $mode
  for i in $(seq 1 50); do $C ping 2>/dev/null | grep -q PONG && break; sleep 0.2; done
  $C debug populate 5000000 k 64 > /dev/null
  for n in $WRITES; do
    $C bgsave > /dev/null; t0=$(date +%s%N)
    sleep 0.3
    s0=$(date +%s%N)
    $C eval "local v = string.rep('n', 64) for i = 0, tonumber(ARGV[1]) - 1 do redis.call('set', 'k:' .. i, v) end return 1" 0 $n > /dev/null
    s1=$(date +%s%N)
    while $C info persistence | grep -q 'rdb_bgsave_in_progress:1'; do sleep 0.02; done
    t1=$(date +%s%N)
    X=$($C debug hybrid-snapshot stats | tr -d '\r'); P=$($C info persistence | tr -d '\r')
    echo "$1,$n,$2,$(((t1 - t0) / 1000000)),$(st "$P" rdb_last_bgsave_status),$(((s1 - s0) / 1000000)),$(st "$X" save_scan_stalls),$(st "$X" save_scan_stall_ms),$(st "$X" save_sections),$(st "$X" save_section_max_us),$(st "$P" last_save_queued_peak),$(st "$X" save_window_pullbacks),$(st "$X" save_window_waits),$(st "$X" save_window_wait_us),$(st "$X" save_window_wait_max_us),$(st "$X" save_overlay_buckets),$(st "$X" save_overlay_clones),$($C dbsize)" >> $OUT
  done
  $C shutdown nosave > /dev/null 2>&1
}
for rep in $(seq 1 $REPS); do
  if [ $((rep % 2)) = 1 ]; then one wait $rep; one overlay $rep; else one overlay $rep; one wait $rep; fi
done
rm -rf $D
echo "LONGSCRIPT_DONE" >> ${OUT%.csv}.log
