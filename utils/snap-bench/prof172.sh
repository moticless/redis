#!/bin/bash
# Run 172 part P: where do SET's cycles go after the two changes? perf record of the server (main
# thread alone on vCPU 0) under set100 at pipeline 200, for stock (up), before (on) and after (m).
# Two recordings per build: a flat one for per-symbol counts, and one with DWARF call graphs, which
# unwind through jemalloc and libc (frame pointers did not, Run 169).
A=$HOME/redis-head; U=$HOME/redis-up; M=$HOME/redis-M
PORT=7610; CLI="$A/src/redis-cli -p $PORT"; BENCH=$A/src/redis-benchmark
D=/mnt/bench/cmdbench; O=$HOME/prof172; T=/mnt/bench/prof172; mkdir -p $O $T
V100=$(head -c 100 /dev/zero | tr '\0' x)
bench() { taskset -c 4-7,12-15 $BENCH -p $PORT -c 50 --threads 6 -P 200 -n $1 -r 10000000 --csv SET key:__rand_int__ $V100; }
for cfg in up on m; do
  case $cfg in
    up) bin=$U/src/redis-server; flags="" ;;
    on) bin=$A/src/redis-server; flags="--hybrid-snapshot yes" ;;
    m)  bin=$M/src/redis-server; flags="--hybrid-snapshot yes" ;;
  esac
  taskset -c 0-1 $bin --port $PORT --bind 127.0.0.1 --save "" --appendonly no --activedefrag no --disable-thp yes \
    --io-threads 1 --daemonize yes --dir $D --dbfilename base.rdb --logfile $D/prof-$cfg.log $flags || exit 1
  for i in $(seq 1 1200); do [ "$($CLI ping 2>/dev/null)" = PONG ] && break; sleep 0.25; done
  PID=$($CLI info server | grep ^process_id | cut -d: -f2 | tr -d '\r'); taskset -cp 0 $PID >/dev/null
  bench 5000000 > /dev/null 2>&1    # warm: every later recording sees the same steady state
  perf record -q -e cycles,instructions -F 6000 -p $PID -o $T/$cfg-flat.data -- bash -c "$(declare -f bench); PORT=$PORT BENCH=$BENCH V100=$V100; bench 20000000" > $O/$cfg-flat.bench 2>/dev/null
  perf record -q -e cycles -F 1500 --call-graph dwarf,8192 -p $PID -o $T/$cfg-cg.data -- bash -c "$(declare -f bench); PORT=$PORT BENCH=$BENCH V100=$V100; bench 10000000" > $O/$cfg-cg.bench 2>/dev/null
  $CLI shutdown nosave >/dev/null 2>&1; sleep 1
  for ev in cycles instructions; do
    perf report -i $T/$cfg-flat.data --stdio --no-children --sort dso,symbol -g none --percent-limit 0.1 2>/dev/null \
      | awk -v ev=$ev '/^# Samples/ {on = ($0 ~ ev)} on' > $O/$cfg-flat-$ev.txt
  done
  perf report -i $T/$cfg-cg.data --stdio --children --sort symbol -g none --percent-limit 0.3 2>/dev/null > $O/$cfg-cg-children.txt
  perf report -i $T/$cfg-cg.data --stdio --no-children --sort symbol -g caller,0.5,callee,function,percent --percent-limit 0.8 2>/dev/null > $O/$cfg-cg-callers.txt
  ls -la $T/$cfg-*.data | awk '{print $5, $9}'
done
echo "=== $(date +%T) PROF172 reports written"
