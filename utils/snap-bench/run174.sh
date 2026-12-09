#!/bin/bash
# Run 174 (TASK-1.72 AC 5, TASK-1.74 AC 3): the scan thread claims one bucket at a time (no batch,
# ~/redis-head) against the scan batch of 32 buckets (c7e2ef009, ~/redis-b32). 4 GB datasets; the
# order of the two alternates per repetition. CSV names: hybrid = no batch, hybrid-before = batch 32.
#   run174.sh smoke    one small cell of each build
#   run174.sh verify   the dump against the fork instant under colliding writes (head), standalone and cluster
#   run174.sh stress   max-rate SETs during back-to-back saves on both builds; records the retained peak per save
#   run174.sh ab       per dataset: idle and loaded saves on eight vCPUs (4 repetitions), then on one
#                      core (server, its threads and the child on vCPU 0; 3 loaded, 2 idle)
#   run174.sh more     6 more repetitions of the one-core mixed cell under 50k writes (the cache of ab must still be there)
#   run174.sh stress1  the max-rate stress with the server, its threads and the child on vCPU 0 (no batch build)
#   run174.sh stress1r stress1's 4000 B dataset with a retained limit of 256 MB (the default before TASK-1.74)
#   run174.sh take     the build that forwards the mailbox once it holds 1 MB (~/redis-take): stress1 twice, stress once
#   run174.sh take2    the same for ~/redis-take2: take plus waits that spin and sleep instead of calling sched_yield()
#   run174.sh take3    the same for ~/redis-take3: the waits of take2 without forwarding the mailbox by size
#   run174.sh take4    the same for ~/redis-take4: take2 with 4096 pause-spins before a wait sleeps (take2: 1024)
#   run174.sh ab2      the loaded cells of ab, three repetitions: ~/$AB2_TREE (hybrid in the CSVs) against the
#                      committed no-batch build (hybrid-before)
#   run174.sh ab2more  five more repetitions of ab2's small cell on eight vCPUs
#   run174.sh ab2more1 six more repetitions of ab2's one-core mixed cell
#   run174.sh ab2more8 five more repetitions of ab2's mixed cell on eight vCPUs (right after ab2more1: its cache)
A=$HOME/redis-head; B=$HOME/redis-b32
cd $A/utils/snap-bench
export HYB=$A/src/redis-server HYB_BEFORE=$B/src/redis-server CLI=$A/src/redis-cli
export SERVER_CPUS="0-3,8-11" LOAD_CPUS="4-7,12-15" BENCH_DIR=/mnt/bench/snap-bench-runs STRESS_DIR=/mnt/bench
L=$HOME/run174.log; PART=$1
warm() {  # warm <dataset> <scale>: populate the RDB cache; this cell is not compared
  rm -rf $BENCH_DIR/cache; rm -f $BENCH_DIR/*.rdb
  CFGS=hybrid-before HOT=1.0 ./run-interleaved.sh $HOME/run174-warm.csv 50000 $1 $2 1 >> $L 2>&1
  rm -f $BENCH_DIR/hybrid-before.rdb
}
cell() {  # cell <csv> <rate> <dataset> <scale> <reps>
  local rep cfg order
  for rep in $(seq 1 $5); do
    if [ $((rep % 2)) = 1 ]; then order="hybrid hybrid-before"; else order="hybrid-before hybrid"; fi
    for cfg in $order; do
      CFGS=$cfg HOT=1.0 ./run-interleaved.sh $1 $2 $3 $4 1 >> $L 2>&1
      rm -f $BENCH_DIR/$cfg.rdb   # one dump at a time: the tmpfs also holds the cache and the save's temp file
    done
  done
}
ws() {  # ws <tree> <name suffix>: waitstress S1 (1M keys x 64 B) and S2 (500k keys x 4000 B) on one build
  local s tag keys saves val
  for s in "s1 1000000 40 64" "s2 500000 30 4000"; do
    read tag keys saves val <<< "$s"
    ./waitstress.sh $1 $tag-$2 $keys $saves 16 $val
    cat $HOME/ws-$tag-$2.txt >> ${STRESS_OUT:-$HOME/run174-stress.txt}
    rm -f $HOME/ws-$tag-$2.txt $STRESS_DIR/waitstress/$tag-$2.rdb   # the 4000 B dumps are 2 GB each
  done
}
echo "=== $(date +%T) start $PART | $(grep REDIS_CFLAGS $A/src/.make-settings) | $(grep REDIS_CFLAGS $B/src/.make-settings)" >> $L
case $PART in
  smoke)
    rm -rf $BENCH_DIR/cache; rm -f $BENCH_DIR/*.rdb
    CFGS="hybrid-before hybrid" HOT=1.0 ./run-interleaved.sh $HOME/run174-smoke.csv 20000 small 0.3 1 >> $L 2>&1 ;;
  verify)
    ./wverify.sh $A run174 1200000 8 >> $L 2>&1
    CLUSTER=1 ./wverify.sh $A run174c 1200000 4 >> $L 2>&1 ;;
  stress)
    ws $A w512; ws $B w512b32; ws $B w512b32; ws $A w512 ;;
  ab)
    for spec in "small 13.5 200000" "mixed 16 50000"; do
      set -- $spec; ds=$1; sc=$2; rate=$3
      warm $ds $sc
      cell $HOME/run174-$ds.csv 0 $ds $sc 4
      cell $HOME/run174-$ds.csv $rate $ds $sc 4
      ( export SERVER_CPUS="0"
        cell $HOME/run174-1core-$ds.csv 50000 $ds $sc 3
        cell $HOME/run174-1core-$ds.csv 0 $ds $sc 2 )
    done ;;
  more)
    ( export SERVER_CPUS="0"; cell $HOME/run174-1core-mixed-more.csv 50000 mixed 16 6 ) ;;
  stress1)
    ( export SERVER_CPUS="0" STRESS_OUT=$HOME/run174-stress-1core.txt; ws $A w512 ) ;;
  stress1r)
    ( export SERVER_CPUS="0"
      ./waitstress.sh $A s2-w512r256 500000 30 16 4000 --hybrid-snapshot-max-retained-bytes 256mb
      cat $HOME/ws-s2-w512r256.txt >> $HOME/run174-stress-1core.txt
      rm -f $HOME/ws-s2-w512r256.txt $STRESS_DIR/waitstress/s2-w512r256.rdb ) ;;
  take|take2|take3|take4)
    T=$HOME/redis-$PART
    ( export SERVER_CPUS="0" STRESS_OUT=$HOME/run174-stress-1core-$PART.txt; ws $T w512; ws $T w512 )
    ( export STRESS_OUT=$HOME/run174-stress-$PART.txt; ws $T w512 ) ;;
  ab2)
    export HYB=$HOME/${AB2_TREE:-redis-take2}/src/redis-server HYB_BEFORE=$A/src/redis-server
    for spec in "small 13.5 200000" "mixed 16 50000"; do
      set -- $spec; ds=$1; sc=$2; rate=$3
      warm $ds $sc
      cell $HOME/run174-ab2-$ds.csv $rate $ds $sc 3
      ( export SERVER_CPUS="0"; cell $HOME/run174-ab2-1core-$ds.csv 50000 $ds $sc 3 )
    done ;;
  ab2more)
    export HYB=$HOME/${AB2_TREE:-redis-take2}/src/redis-server HYB_BEFORE=$A/src/redis-server
    warm small 13.5
    cell $HOME/run174-ab2-small.csv 200000 small 13.5 5 ;;
  ab2more1)
    export HYB=$HOME/${AB2_TREE:-redis-take2}/src/redis-server HYB_BEFORE=$A/src/redis-server
    warm mixed 16
    ( export SERVER_CPUS="0"; cell $HOME/run174-ab2-1core-mixed.csv 50000 mixed 16 6 ) ;;
  ab2more8)
    export HYB=$HOME/${AB2_TREE:-redis-take2}/src/redis-server HYB_BEFORE=$A/src/redis-server
    cell $HOME/run174-ab2-mixed.csv 50000 mixed 16 5 ;;
  *) echo "usage: run174.sh smoke | verify | stress | ab | more | stress1 | stress1r | take | take2 | take3 | take4 | ab2 | ab2more | ab2more1 | ab2more8"; exit 1 ;;
esac
echo "RUN174_${PART}_DONE" >> $L
