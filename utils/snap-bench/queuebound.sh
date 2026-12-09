#!/bin/bash
# queuebound.sh <tree> <outdir> <name> <keys> <valsize> <saves> <nbig> [server flags...]
# The scan thread's queue bound at work: hybrid-snapshot-max-queued-bytes is 1 MB and the child is stopped 300 ms out of
# every 400 ms of each save (STOP=0: never), while SETs go on. One line per save in <outdir>/qb-<name>.txt: the thread's
# stops between buckets and the most the queue was past the bound at one. <nbig> strings of 8 MB are added
# to the <keys> strings of <valsize> bytes (the thread serializes them only in a build where hybrid-snapshot-nofork-max-bytes can be raised past 64 KB).
T=$1; S=$2; NAME=$3; KEYS=$4; VAL=$5; SAVES=$6; NBIG=$7; shift 7
SRV=$T/src/redis-server; C="$T/src/redis-cli -p 36100"; B=$T/src/redis-benchmark
D=$S/qb-$NAME; mkdir -p $D; rm -f $D/*; OUT=$S/qb-$NAME.txt; : > $OUT
$C shutdown nosave > /dev/null 2>&1; sleep 0.5
$SRV --port 36100 --bind 127.0.0.1 --save "" --appendonly no --daemonize yes --dir $D --dbfilename s.rdb --logfile $D/s.log \
  --enable-debug-command yes --hybrid-snapshot yes --hybrid-snapshot-max-queued-bytes 1mb "$@"
for i in $(seq 1 50); do $C ping 2>/dev/null | grep -q PONG && break; sleep 0.2; done
$B -p 36100 -q -t set -r $KEYS -n $((KEYS * 6)) -d $VAL -P 64 -c 16 > /dev/null 2>&1
if [ "$NBIG" -gt 0 ]; then
  head -c 8000000 /dev/urandom > $D/big.bin
  for i in $(seq 1 $NBIG); do $C -x set big:$i < $D/big.bin > /dev/null; done
fi
echo "# $NAME keys=$($C dbsize) val=$VAL nbig=$NBIG stop=${STOP:-1} flags=$* $(grep REDIS_CFLAGS $T/src/.make-settings)" >> $OUT
$B -p 36100 -t set -r $KEYS -n 2000000000 -d $VAL -P 16 -c 8 > /dev/null 2>&1 &
LOAD=$!
sleep 1
for i in $(seq 1 $SAVES); do
  $C bgsave > /dev/null
  sleep 0.05
  PID=$(grep -a -o 'saving started by pid [0-9]*' $D/s.log | tail -n 1 | grep -o '[0-9]*$')
  while $C info persistence | grep -q 'rdb_bgsave_in_progress:1'; do
    if [ "${STOP:-1}" = 1 ]; then kill -STOP $PID 2>/dev/null; sleep 0.3; kill -CONT $PID 2>/dev/null; sleep 0.1; else sleep 0.2; fi
  done
  X=$($C debug hybrid-snapshot stats | tr -d '\r' | grep -E 'save_window_(wait|pullbacks|waits|wait_us|wait_max_us)|save_scan_pauses|save_scan_queue_over_max' | sed 's/hybrid_snapshot_save_//' | tr '\n' ' ')
  P=$($C info persistence | tr -d '\r' | grep -E 'rdb_last_bgsave_status|rdb_last_bgsave_time_sec|hybrid_snapshot_last_save_queued_peak' | tr '\n' ' ')
  echo "save=$i $P $X" >> $OUT
done
kill $LOAD 2>/dev/null; wait $LOAD 2>/dev/null
$C shutdown nosave > /dev/null 2>&1
rm -f $D/big.bin $D/s.rdb $D/temp-*.rdb
echo "QB_DONE $NAME" >> $OUT
