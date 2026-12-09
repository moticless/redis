#!/bin/bash
# probe174.sh <tree> <out> [saves]: the one-core 4000 B max-rate stress with probe174.py sampling each save.
T=$1; OUT=$2; N=${3:-6}
S=$T/src/redis-server; CLI=$T/src/redis-cli; C="$CLI -p 7700"; B=$T/src/redis-benchmark
D=/mnt/bench/waitstress; mkdir -p $D
$C shutdown nosave > /dev/null 2>&1; sleep 1
taskset -c 0 $S --port 7700 --bind 127.0.0.1 --save "" --appendonly no --daemonize yes --dir $D --dbfilename probe.rdb \
  --logfile $D/probe.log --enable-debug-command yes --hybrid-snapshot yes
for i in $(seq 1 50); do $C ping 2>/dev/null | grep -q PONG && break; sleep 0.2; done
taskset -c 4-7,12-15 $B -p 7700 -q -t set -r 500000 -n 3000000 -d 4000 -P 64 -c 16 --threads 4 > /dev/null 2>&1
taskset -c 4-7,12-15 $B -p 7700 -t set -r 500000 -n 2000000000 -d 4000 -P 16 -c 32 --threads 4 > /dev/null 2>&1 &
LOAD=$!
sleep 3
taskset -c 2,3 python3 $HOME/probe174.py $N > $OUT 2>&1
kill $LOAD; wait $LOAD 2>/dev/null
$C shutdown nosave > /dev/null 2>&1; rm -f $D/probe.rdb
echo PROBE_DONE >> $OUT
