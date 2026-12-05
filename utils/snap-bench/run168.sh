#!/bin/bash
# Run 168: the branch head (no overlay: a write inside the window waits for one bucket) against
# b2ff5d5e2 (the kvstore overlay), two binaries, 4 GB datasets, 8 repetitions, the order of the
# two alternating between repetitions. CSV names: hybrid = head, hybrid-before = b2ff5d5e2.
A=$HOME/redis-head; B=$HOME/redis-overlay
cd $A/utils/snap-bench
export HYB=$A/src/redis-server HYB_BEFORE=$B/src/redis-server CLI=$A/src/redis-cli
export SERVER_CPUS="0-3,8-11" LOAD_CPUS="4-7,12-15" BENCH_DIR=/dev/shm/snap-bench-runs
L=$HOME/run168.log
REPS=${REPS:-8}
echo "=== $(date +%T) start $(grep REDIS_CFLAGS $A/src/.make-settings) | $(grep REDIS_CFLAGS $B/src/.make-settings)" >> $L
cell() {  # cell <csv> <rate> <dataset> <scale> <hot>
  for rep in $(seq 1 $REPS); do
    if [ $((rep % 2)) = 1 ]; then export CFGS="hybrid hybrid-before"; else export CFGS="hybrid-before hybrid"; fi
    HOT=$5 ./run-interleaved.sh $1 $2 $3 $4 1 >> $L 2>&1
  done
}
for spec in "mixed1m 16" "mixed 16" "small 13.5"; do
  set -- $spec; ds=$1; sc=$2
  rm -rf $BENCH_DIR/cache; rm -f $BENCH_DIR/hybrid.rdb $BENCH_DIR/hybrid-before.rdb
  CFGS="hybrid-before" HOT=1.0 ./run-interleaved.sh $HOME/run168-warm.csv 50000 $ds $sc 1 >> $L 2>&1   # populates the cache; not compared
  cell $HOME/run168-$ds.csv 50000 $ds $sc 1.0
  [ $ds != mixed1m ] && cell $HOME/run168-$ds.csv 200000 $ds $sc 1.0
  [ $ds = mixed ] && cell $HOME/run168-mixed-hot.csv 50000 $ds $sc 0.2
done
echo RUN168_DONE >> $L
