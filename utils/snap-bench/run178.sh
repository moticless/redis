#!/bin/bash
# Run 178: where listpacks above the 4 KB cap are saved. hybrid = hybrid-snapshot-nofork-max-bytes 4096 (a 9 KB
# listpack hash is a FORK value: the child reads it from its own memory), hybrid-cap64k = 65536 (it is a NOFORK
# value: in the arena, serialized by the scan thread, emitted ahead by a write).
#   run178.sh lp   lphash (400k hashes of 120 fields x 64 B) and lpmix (11.6M strings of 50 B + 290k such hashes),
#                  about 4 GB each: idle and 20k writes/s, the two configurations alternating, 4 repetitions
# TREE: the build (default ~/t-emit).
T=${TREE:-$HOME/t-emit}; cd "$(dirname "$0")"
export HYB=$T/src/redis-server CLI=$T/src/redis-cli
export SERVER_CPUS="0-3,8-11" LOAD_CPUS="4-7,12-15" BENCH_DIR=/mnt/bench/snap-bench-runs
L=$HOME/run178.log; PART=$1
warm() {  # warm <dataset> <scale>: populate the RDB cache; this cell is not compared
  rm -rf $BENCH_DIR/cache; rm -f $BENCH_DIR/*.rdb
  CFGS=hybrid HOT=1.0 ./run-interleaved.sh $HOME/run178-warm.csv 20000 $1 $2 1 >> $L 2>&1
  rm -f $BENCH_DIR/hybrid.rdb
}
cell() {  # cell <csv> <rate> <dataset> <scale> <reps>
  local rep cfg order
  for rep in $(seq 1 $5); do
    if [ $((rep % 2)) = 1 ]; then order="hybrid hybrid-cap64k"; else order="hybrid-cap64k hybrid"; fi
    for cfg in $order; do
      CFGS=$cfg HOT=1.0 ./run-interleaved.sh $1 $2 $3 $4 1 >> $L 2>&1
      rm -f $BENCH_DIR/$cfg.rdb   # one dump at a time: the tmpfs also holds the cache and the save's temp file
    done
  done
}
echo "=== $(date +%T) start $PART | $(grep REDIS_CFLAGS $T/src/.make-settings)" >> $L
case $PART in
  lp)
    for spec in "lphash 10" "lpmix 14.5"; do
      set -- $spec; ds=$1; sc=$2
      warm $ds $sc
      cell $HOME/run178-$ds.csv 0 $ds $sc 4
      cell $HOME/run178-$ds.csv 20000 $ds $sc 4
    done ;;
  *) echo "usage: run178.sh lp"; exit 1 ;;
esac
echo "RUN178_${PART}_DONE" >> $L
