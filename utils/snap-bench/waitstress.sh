#!/bin/bash
# waitstress.sh <tree> <name> <keys> <saves> <pipeline> <valsize> [server flags...]
# Max-rate pipelined SETs over an existing keyspace while BGSAVE runs in a loop; one line of
# window counters per save in ~/ws-<name>.txt. Env: SERVER_CPUS, LOAD_CPUS, CLIENTS,
# EXTRA_SETUP (eval'd once the server is up), EXTRA_POPULATE (eval'd after the populate), EXTRA_LOAD (eval'd in
# the background with the load), STRESS_DIR (parent of the work dir, default /dev/shm).
T=$1; NAME=$2; KEYS=$3; SAVES=$4; PIPE=$5; VAL=$6; shift 6
S=$T/src/redis-server; CLI=$T/src/redis-cli; C="$CLI -p 7700"; B=$T/src/redis-benchmark
SERVER_CPUS=${SERVER_CPUS:-0-3,8-11}; LOAD_CPUS=${LOAD_CPUS:-4-7,12-15}
D=${STRESS_DIR:-/dev/shm}/waitstress; mkdir -p $D; OUT=$HOME/ws-$NAME.txt; : > $OUT
$C shutdown nosave > /dev/null 2>&1; sleep 1
taskset -c $SERVER_CPUS $S --port 7700 --bind 127.0.0.1 --save "" --appendonly no --daemonize yes --dir $D \
  --dbfilename $NAME.rdb --logfile $D/$NAME.log --enable-debug-command yes --latency-monitor-threshold 1 \
  --latency-tracking-info-percentiles "50 99 99.9 99.99 100" --hybrid-snapshot yes "$@"
for i in $(seq 1 50); do $C ping 2>/dev/null | grep -q PONG && break; sleep 0.2; done
if [ -n "$EXTRA_SETUP" ]; then eval "$EXTRA_SETUP"; fi
# Populate: 6 random draws per key leave under 0.3% of the key space empty.
taskset -c $LOAD_CPUS $B -p 7700 -q -t set -r $KEYS -n $((KEYS * 6)) -d $VAL -P 64 -c 16 --threads 4 > /dev/null 2>&1
if [ -n "$EXTRA_POPULATE" ]; then eval "$EXTRA_POPULATE"; fi
echo "# $NAME keys=$($C dbsize) used=$($C info memory | tr -d '\r' | grep '^used_memory_human') pipe=$PIPE val=$VAL cpus=$SERVER_CPUS flags=$* $(grep REDIS_CFLAGS $T/src/.make-settings)" >> $OUT
taskset -c $LOAD_CPUS $B -p 7700 -t set -r $KEYS -n 2000000000 -d $VAL -P $PIPE -c ${CLIENTS:-32} --threads 4 > /dev/null 2>&1 &
LOAD=$!
XLOAD=
if [ -n "$EXTRA_LOAD" ]; then eval "$EXTRA_LOAD" > /dev/null 2>&1 & XLOAD=$!; fi
sleep 3
$C config resetstat > /dev/null; $C latency reset > /dev/null
for i in $(seq 1 $SAVES); do
  $C bgsave > /dev/null
  sleep 0.05
  while $C info persistence | grep -q 'rdb_bgsave_in_progress:1'; do sleep 0.05; done
  X=$($C debug hybrid-snapshot stats | tr -d '\r' | grep -E 'save_window_|save_scan_pauses|save_scan_queue_over_max|save_scan_stall|save_sections|save_section_max_us|save_overlay_buckets|save_overlay_clones|last_save_inplace_writes' | sed 's/hybrid_snapshot_save_//' | tr '\n' ' ')
  P=$($C info persistence | tr -d '\r' | grep -E 'rdb_last_bgsave_status|rdb_last_bgsave_time_sec|hybrid_snapshot_last_save_queued_peak|hybrid_snapshot_last_save_retained_peak' | tr '\n' ' ')
  O=$($C info stats | tr -d '\r' | grep -E 'instantaneous_ops_per_sec' | tr '\n' ' ')
  echo "save=$i $P $O $X" >> $OUT
done
kill $LOAD $XLOAD 2>/dev/null; wait $LOAD 2>/dev/null   # benchmarks started by EXTRA_LOAD end with the server
echo "# latency: $($C latency latest | tr '\n' ' ')" >> $OUT
echo "# cmdstat: $($C info commandstats | tr -d '\r' | grep -E 'cmdstat_(set|hset|lpush|rpoplpush)' | tr '\n' ' ')" >> $OUT
echo "# latencystats: $($C info latencystats | tr -d '\r' | grep -E 'latency_percentiles_usec_(set|hset|lpush|rpoplpush)' | tr '\n' ' ')" >> $OUT
echo "# saves: $($C info stats | tr -d '\r' | grep -E 'hybrid_snapshot_saves|retained_limit' | tr '\n' ' ') $($C info persistence | tr -d '\r' | grep -E 'hybrid_snapshot_(saves|retained_limit_aborts|retained_limit_fallbacks)' | tr '\n' ' ')" >> $OUT
$C shutdown nosave > /dev/null 2>&1
echo "WS_DONE $NAME" >> $OUT
