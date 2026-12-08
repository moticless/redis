#!/bin/bash
# After part D: where do SET's extra instructions go with the feature on? perf record of the
# server (main thread alone on vCPU 0) under set100 at pipeline 200, for stock, off and on.
A=$HOME/redis-head; U=$HOME/redis-up
PORT=7610; CLI="$A/src/redis-cli -p $PORT"; BENCH=$A/src/redis-benchmark
D=/mnt/bench/cmdbench; O=$HOME/prof169; mkdir -p $O
V100=$(head -c 100 /dev/zero | tr '\0' x)
for cfg in up off on; do
  case $cfg in
    up)  bin=$U/src/redis-server; flags="" ;;
    off) bin=$A/src/redis-server; flags="--hybrid-snapshot no" ;;
    on)  bin=$A/src/redis-server; flags="--hybrid-snapshot yes" ;;
  esac
  taskset -c 0-1 $bin --port $PORT --bind 127.0.0.1 --save "" --appendonly no --activedefrag no --disable-thp yes \
    --io-threads 1 --daemonize yes --dir $D --dbfilename base.rdb --logfile $D/prof-$cfg.log $flags || exit 1
  for i in $(seq 1 1200); do [ "$($CLI ping 2>/dev/null)" = PONG ] && break; sleep 0.25; done
  PID=$($CLI info server | grep ^process_id | cut -d: -f2 | tr -d '\r'); taskset -cp 0 $PID >/dev/null
  for t in set get; do
    if [ $t = set ]; then cmd="SET key:__rand_int__ $V100"; else cmd="GET key:__rand_int__"; fi
    perf record -q -e cycles,instructions -F 4000 -g -p $PID -o $O/$cfg-$t.data -- \
      taskset -c 4-7,12-15 $BENCH -p $PORT -c 50 --threads 6 -P 200 -n 20000000 -r 10000000 --csv $cmd > $O/$cfg-$t.bench 2>/dev/null
    for ev in cycles instructions; do
      perf report -i $O/$cfg-$t.data --stdio --no-children --sort symbol -g none --percent-limit 0.4 2>/dev/null \
        | awk -v ev=$ev '/^# Samples/ {on = ($0 ~ ev)} on' > $O/$cfg-$t-$ev.txt
    done
  done
  $CLI shutdown nosave >/dev/null 2>&1; sleep 1
done
rm -f $O/*.data.old
echo PROF169_DONE >> $HOME/run169.log
