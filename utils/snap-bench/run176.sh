#!/bin/bash
# Run 176: a child slower than the writes. The dump goes to the instance's EBS disk (about 150 MB/s)
# instead of tmpfs, under writes of 4000 B values at a fixed rate and at max rate.
#   run176.sh slow    str4k (200k keys x 4000 B, 0.8 GB) at 0 to 80k writes/s, dump on the disk: retained limit
#                     64 MB (hybrid), 256 MB (hybrid-r256) and the classic save (hybrid-off); 3 repetitions,
#                     the three configurations alternating
#   run176.sh fast    the cells of hybrid with the dump on tmpfs, once
#   run176.sh stress  max-rate SETs (200k keys x 4000 B) during 10 back-to-back saves to the disk, at 64 MB and at 256 MB
#   run176.sh band    one repetition of the 64 MB cells of slow (RATES=100000,120000,160000: the rates at which
#                     the mailbox peaks near the limit), for an A/B of two builds by TREE and TAG
# TREE: the build (default ~/redis-take4, the tree of Run 175). TAG: suffix of the result files.
T=${TREE:-$HOME/redis-take4}; TAG=${TAG:-}; cd "$(dirname "$0")"
export HYB=$T/src/redis-server CLI=$T/src/redis-cli
export SERVER_CPUS="0-3,8-11" LOAD_CPUS="4-7,12-15" BENCH_DIR=/mnt/bench/snap-bench-runs
SLOW=$HOME/slow; mkdir -p $SLOW; L=$HOME/run176.log; PART=$1
RATES=${RATES:-0,10000,20000,30000,40000,60000,80000}
case $PART in
  slow)
    rm -f $BENCH_DIR/*.rdb $SLOW/*.rdb
    for rep in 1 2 3; do
      for cfg in hybrid hybrid-r256 hybrid-off; do
        CFGS=$cfg DUMP_DIR=$SLOW LOAD_FACTOR=3 ./run.sh $HOME/run176-slow$TAG.csv $RATES str4k 1.0 1 >> $L 2>&1
        rm -f $SLOW/*.rdb   # the disk holds one dump and the temp file of the next
      done
    done ;;
  fast)
    CFGS=hybrid LOAD_FACTOR=3 ./run.sh $HOME/run176-fast$TAG.csv $RATES str4k 1.0 1 >> $L 2>&1
    rm -f $BENCH_DIR/*.rdb ;;
  band)
    CFGS=hybrid DUMP_DIR=$SLOW LOAD_FACTOR=3 ./run.sh $HOME/run176-band$TAG.csv $RATES str4k 1.0 1 >> $L 2>&1
    rm -f $SLOW/*.rdb ;;
  stress)
    for lim in 64 256; do
      STRESS_DIR=$SLOW ./waitstress.sh $T s2slow-r$lim 200000 10 16 4000 --hybrid-snapshot-max-retained-bytes ${lim}mb
      cat $HOME/ws-s2slow-r$lim.txt >> $HOME/run176-stress-slow$TAG.txt
      rm -f $HOME/ws-s2slow-r$lim.txt $SLOW/waitstress/s2slow-r$lim.rdb
    done ;;
  *) echo "usage: run176.sh slow | fast | band | stress"; exit 1 ;;
esac
echo "RUN176_${PART}${TAG}_DONE" >> $L
