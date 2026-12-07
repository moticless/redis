#!/bin/bash
# Needs the tree Run 167 measured (the hybrid-snapshot-window-wait switch and run.sh's hybrid-wait /
# hybrid-overlay configs, both removed since): see RESULTS.md, Run 167.
# Run 167: wait mode vs overlay mode of the same binary (per-bucket build), 4 GB datasets, 4 repetitions,
# the order of the two configurations alternating between repetitions.
T=$HOME/redis-wait2
cd $T/utils/snap-bench
export HYB=$T/src/redis-server CLI=$T/src/redis-cli
export SERVER_CPUS="0-3,8-11" LOAD_CPUS="4-7,12-15" BENCH_DIR=/dev/shm/snap-bench-runs
L=$HOME/run167.log
echo "=== $(date +%T) start $(grep REDIS_CFLAGS $T/src/.make-settings)" >> $L
cell() {  # cell <csv> <rate> <dataset> <scale> <hot>
  for rep in 1 2 3 4; do
    if [ $((rep % 2)) = 1 ]; then export CFGS="hybrid-wait hybrid-overlay"; else export CFGS="hybrid-overlay hybrid-wait"; fi
    HOT=$5 ./run-interleaved.sh $1 $2 $3 $4 1 >> $L 2>&1
  done
}
for spec in "mixed1m 16" "mixed 16" "small 13.5"; do
  set -- $spec; ds=$1; sc=$2
  rm -rf $BENCH_DIR/cache; rm -f $BENCH_DIR/hybrid-wait.rdb $BENCH_DIR/hybrid-overlay.rdb
  CFGS="hybrid-overlay" HOT=1.0 ./run-interleaved.sh $HOME/run167-warm.csv 50000 $ds $sc 1 >> $L 2>&1   # populates the cache; not compared
  cell $HOME/run167-$ds.csv 50000 $ds $sc 1.0
  [ $ds != mixed1m ] && cell $HOME/run167-$ds.csv 200000 $ds $sc 1.0
  [ $ds = mixed ] && cell $HOME/run167-mixed-hot.csv 50000 $ds $sc 0.2
done
echo RUN167_DONE >> $L
