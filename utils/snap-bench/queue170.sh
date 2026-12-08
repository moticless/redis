#!/bin/bash
# Run 170 part Q: the scan thread's queue bound on mixed1m. hybrid-snapshot-max-queued-bytes at its
# 100 MB default against 48, 16 and 4 MB on 8 cores, and against 16 MB on one core; idle and 50k writes/s.
A=$HOME/redis-head; U=$HOME/redis-up
while ! grep -q "PROTO170_DONE\|PROTO170_FAILED" ~/run170.log 2>/dev/null; do sleep 30; done
cd $A/utils/snap-bench
export HYB=$A/src/redis-server UP=$U/src/redis-server VALKEY=$HOME/valkey/src/valkey-server CLI=$A/src/redis-cli
export LOAD_CPUS="4-7,12-15" BENCH_DIR=/mnt/bench/snap-bench-runs
L=$HOME/run170-queue.log
cell() {  # cell <csv> <rate> <reps> <cfg>...: the order of the configs rotates per repetition
  local csv=$1 rate=$2 reps=$3; shift 3
  local cfgs=("$@") n=$#
  for rep in $(seq 1 $reps); do
    for i in $(seq 0 $((n - 1))); do
      local cfg=${cfgs[$(( (i + rep - 1) % n ))]}
      CFGS=$cfg HOT=1.0 ./run-interleaved.sh $csv $rate mixed1m 16 1 >> $L 2>&1
      rm -f $BENCH_DIR/$cfg.rdb
    done
  done
}
export SERVER_CPUS="0-3,8-11"          # the populate keeps its eight vCPUs
rm -rf $BENCH_DIR/cache; rm -f $BENCH_DIR/*.rdb
CFGS=up HOT=1.0 ./run-interleaved.sh $HOME/run170-queue-warm.csv 50000 mixed1m 16 1 >> $L 2>&1; rm -f $BENCH_DIR/up.rdb
for rate in 0 50000; do cell $HOME/run170-queue-8core.csv $rate 2 hybrid-w512b32 hybrid-w512b32q48 hybrid-w512b32q16 hybrid-w512b32q4; done
export SERVER_CPUS="0"
for rate in 0 50000; do cell $HOME/run170-queue-1core.csv $rate 2 hybrid-w512b32 hybrid-w512b32q16; done
echo QUEUE170_DONE >> $L
