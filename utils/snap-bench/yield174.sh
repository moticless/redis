#!/bin/bash
# yield174.sh <tree> <out>: the one-core 4000 B max-rate stress; counts sched_yield calls per thread over 20 s of back-to-back saves.
T=$1; OUT=$2
S=$T/src/redis-server; CLI=$T/src/redis-cli; C="$CLI -p 7700"; B=$T/src/redis-benchmark
D=/mnt/bench/waitstress; mkdir -p $D
$C shutdown nosave > /dev/null 2>&1; sleep 1
taskset -c 0 $S --port 7700 --bind 127.0.0.1 --save "" --appendonly no --daemonize yes --dir $D --dbfilename probe.rdb \
  --logfile $D/probe.log --enable-debug-command yes --hybrid-snapshot yes
for i in $(seq 1 50); do $C ping 2>/dev/null | grep -q PONG && break; sleep 0.2; done
taskset -c 4-7,12-15 $B -p 7700 -q -t set -r 500000 -n 3000000 -d 4000 -P 64 -c 16 --threads 4 > /dev/null 2>&1
taskset -c 4-7,12-15 $B -p 7700 -t set -r 500000 -n 2000000000 -d 4000 -P 16 -c 32 --threads 4 > /dev/null 2>&1 &
LOAD=$!
sleep 3
PID=$($C info server | tr -d '\r' | grep '^process_id' | cut -d: -f2)
( for i in $(seq 1 40); do $C bgsave > /dev/null; sleep 0.05; while $C info persistence | grep -q 'rdb_bgsave_in_progress:1'; do sleep 0.05; done; done ) &
LOOP=$!
sudo perf record -q -e syscalls:sys_enter_sched_yield -p $PID -o /mnt/bench/yield.data -- sleep 20 > $HOME/yield-perf.out 2>&1
kill $LOOP 2>/dev/null
{ echo "# sched_yield calls by thread name, 20 s"; sudo perf report -i /mnt/bench/yield.data --sort comm --stdio -n 2>/dev/null | grep -v "^#" | grep -v "^$"
  $C info persistence | tr -d '\r' | grep -E "retained_limit_aborts|hybrid_snapshot_saves"; } > $OUT 2>&1
kill $LOAD; wait $LOAD 2>/dev/null
$C shutdown nosave > /dev/null 2>&1; rm -f $D/probe.rdb; sudo rm -f /mnt/bench/yield.data
echo YIELD_DONE >> $OUT
