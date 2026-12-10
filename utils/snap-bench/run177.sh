#!/bin/bash
# Run 177: the retained limit checked in beforeSleep (tree t-emit), and that build without the single
# sched_yield() after a pullback (tree t-noyield), under the max-rate stress of Run 174.
#   run177.sh stress <tree> <tag>   S1 (1M keys x 64 B) and S2 (500k keys x 4000 B): the server, its threads and the
#                                   child on vCPU 0, twice (run177-stress-1core-<tag>.txt); then on eight vCPUs,
#                                   once (run177-stress-<tag>.txt)
T=$2; TAG=$3; cd "$(dirname "$0")"
export SERVER_CPUS="0-3,8-11" LOAD_CPUS="4-7,12-15" STRESS_DIR=/mnt/bench
L=$HOME/run177.log; PART=$1
ws() {  # ws <name suffix>
  local s tag keys saves val
  for s in "s1 1000000 40 64" "s2 500000 30 4000"; do
    read tag keys saves val <<< "$s"
    ./waitstress.sh $T $tag-$1 $keys $saves 16 $val
    cat $HOME/ws-$tag-$1.txt >> $STRESS_OUT
    rm -f $HOME/ws-$tag-$1.txt $STRESS_DIR/waitstress/$tag-$1.rdb   # the 4000 B dumps are 2 GB each
  done
}
echo "=== $(date +%T) start $PART $T $TAG | $(grep REDIS_CFLAGS $T/src/.make-settings)" >> $L
case $PART in
  stress)
    ( export SERVER_CPUS="0" STRESS_OUT=$HOME/run177-stress-1core-$TAG.txt; ws w512; ws w512 )
    ( export STRESS_OUT=$HOME/run177-stress-$TAG.txt; ws w512 ) ;;
  *) echo "usage: run177.sh stress <tree> <tag>"; exit 1 ;;
esac
echo "RUN177_${PART}_${TAG}_DONE" >> $L
