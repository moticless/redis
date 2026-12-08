#!/bin/bash
# wverify.sh <tree> <name> <keys> <iters> [yes|no]: is the snapshot the fork-instant dataset when writes collide with the scan?
# The fifth argument is for a tree that still has the hybrid-snapshot-window-wait switch (Run 167).
# Each iteration: populate, DEBUG DIGEST, BGSAVE, then max-rate writes (overwrite, delete, append, hash and list edits,
# new keys) until the save ends; the dump is loaded into a second server and its digest compared.
# Env CLUSTER=1: both servers are cluster nodes owning every slot (16384 small dicts).
# Env EXTRA_SETUP: eval'd once both servers are up; STRESS_DIR: parent of the work dir (default /dev/shm).
T=$1; NAME=$2; KEYS=$3; IT=$4; MODE=$5
S=$T/src/redis-server; CLI=$T/src/redis-cli; C="$CLI -p 7700"; C2="$CLI -p 7701"; B=$T/src/redis-benchmark
LC=4-7,12-15
D=${STRESS_DIR:-/dev/shm}/wverify; mkdir -p $D; OUT=$HOME/wv-$NAME.txt; : > $OUT
X1=; X2=
if [ "${CLUSTER:-0}" = 1 ]; then X1="--cluster-enabled yes --cluster-bus-port-protected-mode no --cluster-config-file n1.conf"; X2="--cluster-enabled yes --cluster-bus-port-protected-mode no --cluster-config-file n2.conf"; fi
$C shutdown nosave > /dev/null 2>&1; $C2 shutdown nosave > /dev/null 2>&1; sleep 1
taskset -c 0-3,8-11 $S --port 7700 --bind 127.0.0.1 --save "" --appendonly no --daemonize yes --dir $D --dbfilename v.rdb \
  --logfile $D/v.log --enable-debug-command yes --hybrid-snapshot yes ${MODE:+--hybrid-snapshot-window-wait $MODE} $X1
taskset -c 4-5 $S --port 7701 --bind 127.0.0.1 --save "" --appendonly no --daemonize yes --dir $D --dbfilename v2.rdb \
  --logfile $D/v2.log --enable-debug-command yes $X2
for i in $(seq 1 50); do $C ping 2>/dev/null | grep -q PONG && $C2 ping 2>/dev/null | grep -q PONG && break; sleep 0.2; done
if [ "${CLUSTER:-0}" = 1 ]; then
  $C cluster addslotsrange 0 16383 > /dev/null; $C2 cluster addslotsrange 0 16383 > /dev/null
  for i in $(seq 1 50); do $C cluster info | grep -q cluster_state:ok && $C2 cluster info | grep -q cluster_state:ok && break; sleep 0.2; done
fi
if [ -n "$EXTRA_SETUP" ]; then eval "$EXTRA_SETUP"; fi   # e.g. '$C debug hybrid-snapshot window-buckets 512'
H=$((KEYS / 10))
bad=0
for i in $(seq 1 $IT); do
  $C flushall > /dev/null
  taskset -c $LC $B -p 7700 -q -t set -r $KEYS -n $((KEYS * 6)) -d 64 -P 64 -c 16 --threads 4 > /dev/null 2>&1
  taskset -c $LC $B -p 7700 -q -r $H -n $((H * 20)) -P 64 -c 16 hset h:__rand_int__ f:__rand_int__ oooooooo > /dev/null 2>&1
  taskset -c $LC $B -p 7700 -q -r $H -n $((H * 20)) -P 64 -c 16 rpush l:__rand_int__ oooooooo > /dev/null 2>&1
  N0=$($C dbsize); D0=$($C debug digest)
  $C bgsave > /dev/null
  taskset -c $LC $B -p 7700 -r $KEYS -n 2000000000 -P 16 -c 16 --threads 2 set key:__rand_int__ NNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNN > /dev/null 2>&1 &
  L1=$!
  taskset -c $LC $B -p 7700 -r $KEYS -n 2000000000 -P 16 -c 8 del key:__rand_int__ > /dev/null 2>&1 &
  L2=$!
  taskset -c $LC $B -p 7700 -r $KEYS -n 2000000000 -P 16 -c 8 append key:__rand_int__ NNNNNNNN > /dev/null 2>&1 &
  L3=$!
  taskset -c $LC $B -p 7700 -r $H -n 2000000000 -P 16 -c 8 hset h:__rand_int__ f:__rand_int__ NNNNNNNN > /dev/null 2>&1 &
  L4=$!
  taskset -c $LC $B -p 7700 -r $H -n 2000000000 -P 16 -c 4 lpop l:__rand_int__ > /dev/null 2>&1 &
  L5=$!
  taskset -c $LC $B -p 7700 -r $KEYS -n 2000000000 -P 16 -c 4 set fresh:__rand_int__ NNNNNNNN > /dev/null 2>&1 &
  L6=$!
  sleep 0.05
  while $C info persistence | grep -q 'rdb_bgsave_in_progress:1'; do sleep 0.05; done
  kill $L1 $L2 $L3 $L4 $L5 $L6 2>/dev/null; wait $L1 $L2 $L3 $L4 $L5 $L6 2>/dev/null
  X=$($C debug hybrid-snapshot stats | tr -d '\r' | grep -E 'save_window_(pullbacks|waits|waits_ahead|wait_us|wait_max_us)|save_overlay_buckets|last_save_inplace_writes' | sed 's/hybrid_snapshot_save_//' | tr '\n' ' ')
  ST=$($C info persistence | tr -d '\r' | grep -E 'rdb_last_bgsave_status' | tr '\n' ' ')
  N1=$($C dbsize)
  cp $D/v.rdb $D/v2.rdb
  $C2 debug reload nosave > /dev/null
  N2=$($C2 dbsize); D2=$($C2 debug digest)
  if [ -n "$D0" ] && [ "${N0:-0}" -gt 0 ] && [ "$D0" = "$D2" ] && [ "$N0" = "$N2" ]; then R=EQUAL; else R=DIFFERENT; bad=$((bad + 1)); cp $D/v.rdb $HOME/wv-$NAME-bad-$i.rdb; fi
  echo "iter=$i $R keys_at_fork=$N0 keys_after_writes=$N1 keys_in_dump=$N2 $ST $X" >> $OUT
done
$C shutdown nosave > /dev/null 2>&1; $C2 shutdown nosave > /dev/null 2>&1
rm -rf $D
echo "WV_DONE $NAME bad=$bad" >> $OUT
