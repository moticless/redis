#!/bin/bash
# Run 169 (TASK-1.69 AC 7): window and batch defaults on the dict of 64-byte buckets, then the
# branch against stock ff28c55fc and Valkey's forkless save (unstable 2e7b1c8). 4 GB datasets; the
# order of the configs rotates per repetition.
#   run169.sh window        the window (256..4096 buckets) at the batch of 128
#   run169.sh batch <W>     the batch (32..256 buckets) at a window of W
#   run169.sh h2h [cfg]     hybrid (cfg, default the built-in window and batch) against stock and Valkey forkless, 6 repetitions
#   run169.sh h2h1 [cfg] [ds:scale...]   the same three on one core (server, its threads and the child on vCPU 0), 3 repetitions
A=$HOME/redis-head; U=$HOME/redis-up
cd $A/utils/snap-bench
export HYB=$A/src/redis-server UP=$U/src/redis-server VALKEY=$HOME/valkey/src/valkey-server CLI=$A/src/redis-cli
export SERVER_CPUS="0-3,8-11" LOAD_CPUS="4-7,12-15" BENCH_DIR=/mnt/bench/snap-bench-runs
L=$HOME/run169.log; PART=$1
warm() {  # warm <dataset> <scale> [cfg...]: populate the RDB cache (one per RDB format); these cells are not compared
  local ds=$1 sc=$2 cfg; shift 2
  rm -rf $BENCH_DIR/cache; rm -f $BENCH_DIR/*.rdb
  for cfg in ${@:-up}; do
    CFGS=$cfg HOT=1.0 ./run-interleaved.sh $HOME/run169-warm.csv 50000 $ds $sc 1 >> $L 2>&1
    rm -f $BENCH_DIR/$cfg.rdb
  done
}
cell() {  # cell <csv> <rate> <dataset> <scale> <hot> <reps> <cfg>...
  local csv=$1 rate=$2 ds=$3 sc=$4 hot=$5 reps=$6; shift 6
  local cfgs=("$@") n=$#
  for rep in $(seq 1 $reps); do
    for i in $(seq 0 $((n - 1))); do
      local cfg=${cfgs[$(( (i + rep - 1) % n ))]}
      CFGS=$cfg HOT=$hot ./run-interleaved.sh $csv $rate $ds $sc 1 >> $L 2>&1
      rm -f $BENCH_DIR/$cfg.rdb   # one dump at a time: the tmpfs also holds the cache and the save's temp file
    done
  done
}
sweep() {  # sweep <csv prefix> <cfg>...
  local pre=$1; shift
  warm small 13.5
  cell $pre-small.csv 0 small 13.5 1.0 4 "$@"
  cell $pre-small.csv 200000 small 13.5 1.0 4 "$@"
  warm mixed 16
  cell $pre-mixed-hot.csv 50000 mixed 16 0.2 4 "$@"
}
echo "=== $(date +%T) start $PART $2 | $(grep REDIS_CFLAGS $A/src/.make-settings) | $(grep REDIS_CFLAGS $U/src/.make-settings)" >> $L
case $PART in
  window) sweep $HOME/run169w hybrid-w256b128 hybrid-w512b128 hybrid-w1024b128 hybrid-w2048b128 hybrid-w4096b128 ;;
  batch)  W=${2:?window}; ref=hybrid-w2048b128; [ $W = 2048 ] && ref=   # the current defaults ride along as a reference
          sweep $HOME/run169b hybrid-w${W}b32 hybrid-w${W}b64 hybrid-w${W}b128 hybrid-w${W}b256 $ref ;;
  h2h)
    H=${2:-hybrid}
    for spec in "mixed1m 16" "mixed 16" "small 13.5"; do
      set -- $spec; ds=$1; sc=$2
      warm $ds $sc up valkey-forkless
      cell $HOME/run169-$ds.csv 0 $ds $sc 1.0 6 $H up valkey-forkless
      cell $HOME/run169-$ds.csv 50000 $ds $sc 1.0 6 $H up valkey-forkless
      [ $ds != mixed1m ] && cell $HOME/run169-$ds.csv 200000 $ds $sc 1.0 6 $H up valkey-forkless
      [ $ds = mixed ] && cell $HOME/run169-mixed-hot.csv 50000 $ds $sc 0.2 6 $H up valkey-forkless
    done ;;
  h2h1)
    H=${2:-hybrid}
    for spec in ${3:-mixed:16 small:13.5}; do
      ds=${spec%:*}; sc=${spec#*:}
      warm $ds $sc up valkey-forkless          # the populate keeps its eight vCPUs
      for rate in 0 20000 50000; do
        ( export SERVER_CPUS="0"; cell $HOME/run169-1core-$ds.csv $rate $ds $sc 1.0 3 $H up valkey-forkless )
      done
    done ;;
  *) echo "usage: run169.sh window | batch <W> | h2h [cfg] | h2h1 [cfg] [ds:scale...]"; exit 1 ;;
esac
echo "RUN169_${PART}_DONE" >> $L
