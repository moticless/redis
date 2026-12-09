#!/bin/bash
# Steady-state command cost with NO save running (run 169 part D): stock, our build with the
# feature off, our build with it on. One RDB is built once and loaded by every server start, so
# the three see the same bytes. Pipeline 1 gives the latency a client sees, pipeline 200 the CPU
# cost per command (the server core is the bottleneck); perf counts the server's instructions.
#   cmdbench.sh [csv] [reps]      env: A, U (trees), CFGS, KEYS, BIGS, HASHES, FIELDS, NREQ1, NREQ200, PIPES
#   VARIANTS="name=tree[:off] ..." adds configs that run another tree (feature on unless :off);
#   TESTS="set100 set1k ..." runs only those tests.
A=${A:-$HOME/redis-head}; U=${U:-$HOME/redis-up}
PORT=7610; CLI="$A/src/redis-cli -p $PORT"; BENCH=$A/src/redis-benchmark
D=${BENCH_DIR:-/mnt/bench/cmdbench}; mkdir -p $D
CSV=${1:-$HOME/run169-cmd.csv}; REPS=${2:-5}; MEM=${CSV%.csv}-mem.csv
SERVER_CPUS=${SERVER_CPUS:-0-1}; LOAD_CPUS=${LOAD_CPUS:-4-7,12-15}
KEYS=${KEYS:-10000000}     # strings of 100 B (single allocation, in the arena when the feature is on)
BIGS=${BIGS:-300000}       # strings of 8 KB (above hybrid-snapshot-nofork-max-bytes: the default heap)
HASHES=${HASHES:-2000000}  # listpack hashes of 8 fields
FIELDS=${FIELDS:-1000000}  # fields of one hashtable-encoded hash
MIDS=${MIDS:-1000000}      # strings of 1 KB, not in the RDB: set1k adds them, then overwrites
NREQ1=${NREQ1:-2000000}; NREQ200=${NREQ200:-20000000}   # requests per test at pipeline 1 and at a deeper one
x() { head -c $1 /dev/zero | tr '\0' x; }
V100=$(x 100); V1K=$(x 1024); V8K=$(x 8192); V32=$(x 32)

start() {  # start <cfg>: sets PID; the main thread alone on the first server cpu
  local bin flags
  case $1 in
    up)  bin=$U/src/redis-server; flags="" ;;
    off) bin=$A/src/redis-server; flags="--hybrid-snapshot no" ;;
    on)  bin=$A/src/redis-server; flags="--hybrid-snapshot yes" ;;
    *)   local spec; for spec in $VARIANTS; do [ "${spec%%=*}" = "$1" ] && bin=${spec#*=}; done
         [ -n "$bin" ] || { echo "unknown cfg $1"; return 1; }
         flags="--hybrid-snapshot yes"; [ "${bin%:off}" != "$bin" ] && flags="--hybrid-snapshot no"
         bin=${bin%:off}/src/redis-server ;;
  esac
  taskset -c $SERVER_CPUS $bin --port $PORT --bind 127.0.0.1 --save "" --appendonly no --activedefrag no --disable-thp yes \
    --io-threads 1 --daemonize yes --dir $D --dbfilename base.rdb --logfile $D/$1.log $flags || return 1
  for i in $(seq 1 1200); do [ "$($CLI ping 2>/dev/null)" = PONG ] && break; sleep 0.25; done
  PID=$($CLI info server | grep ^process_id | cut -d: -f2 | tr -d '\r')
  [ -n "$PID" ] && taskset -cp ${SERVER_CPUS%%[-,]*} $PID >/dev/null
}
stop() { $CLI shutdown nosave >/dev/null 2>&1; sleep 1; }

populate() {  # every key the tests address exists, so SET and HSET overwrite and GET and HGET hit
  local step a
  local set='local v=ARGV[4] for i=tonumber(ARGV[2]),tonumber(ARGV[3]) do redis.call("SET", string.format("%s:%012d", ARGV[1], i), v) end'
  local hs='local v=ARGV[3] for i=tonumber(ARGV[1]),tonumber(ARGV[2]) do redis.call("HSET", string.format("hash:%012d", i), "f0",v,"f1",v,"f2",v,"f3",v,"f4",v,"f5",v,"f6",v,"f7",v) end'
  local hb='local v=ARGV[3] for i=tonumber(ARGV[1]),tonumber(ARGV[2]) do redis.call("HSET", "myhash", string.format("element:%012d", i), v) end'
  chunks() { local n=$1 step=$2; for a in $(seq 0 $step $((n - 1))); do local b=$((a + step - 1)); [ $b -ge $n ] && b=$((n - 1)); echo "$a $b"; done; }
  chunks $KEYS 500000 | while read a b; do $CLI eval "$set" 0 key $a $b $V100 >/dev/null; done
  chunks $BIGS 20000 | while read a b; do $CLI eval "$set" 0 big $a $b $V8K >/dev/null; done
  chunks $HASHES 200000 | while read a b; do $CLI eval "$hs" 0 $a $b $V32 >/dev/null; done
  chunks $FIELDS 200000 | while read a b; do $CLI eval "$hb" 0 $a $b $V32 >/dev/null; done
}

perf stat -e instructions true >/dev/null 2>&1 && PERF=1 || PERF=0
run_test() {  # run_test <cfg> <rep> <name> <keyspace> <pipeline> <requests> <command...>
  local cfg=$1 rep=$2 name=$3 R=$4 P=$5 n=$6; shift 6
  [ -z "$TESTS" ] || [[ " $TESTS " == *" $name "* ]] || return 0
  local ins="" cyc="" line
  local cmd=(taskset -c $LOAD_CPUS $BENCH -p $PORT -c 50 --threads 6 -P $P -n $n -r $R --csv "$@")
  if [ $PERF = 1 ]; then
    # perf counts the server (-p) for as long as its workload command, the benchmark, runs
    line=$(perf stat -x, -e instructions,cycles -p $PID -o $D/perf.out -- "${cmd[@]}" 2>/dev/null | tail -1)
    ins=$(awk -F, '$3 ~ /^instructions/ {print $1}' $D/perf.out); cyc=$(awk -F, '$3 ~ /^cycles/ {print $1}' $D/perf.out)
  else
    line=$("${cmd[@]}" 2>/dev/null | tail -1)
  fi
  # "command","rps","avg","min","p50","p95","p99","max"
  echo "$line" | awk -F'","' -v pre="$cfg,$rep,$name,$P,$n" -v post="$ins,$cyc" \
    '{m=$NF; gsub(/"/,"",m); print pre "," $(NF-6) "," $(NF-5) "," $(NF-3) "," $(NF-1) "," m "," post}' >> $CSV
}

if [ ! -s $D/base.rdb ]; then
  echo "=== $(date +%T) populate"
  start up || exit 1; populate
  echo "dbsize $($CLI dbsize) used $($CLI info memory | grep ^used_memory_human | tr -d '\r')"
  $CLI save >/dev/null; stop
fi
[ -s $CSV ] || echo "cfg,rep,test,pipeline,requests,rps,avg_ms,p50_ms,p99_ms,max_ms,instructions,cycles" > $CSV
[ -s $MEM ] || echo "cfg,rep,dbsize,used_memory,used_memory_rss,allocator_frag_bytes,allocator_rss_bytes" > $MEM
cfgs=(${CFGS:-up off on}); nc=${#cfgs[@]}
for rep in $(seq 1 $REPS); do
  for i in $(seq 0 $((nc - 1))); do
    cfg=${cfgs[$(( (i + rep - 1) % nc ))]}   # the order rotates per repetition
    start $cfg || { echo "$cfg: start failed"; exit 1; }
    echo "=== $(date +%T) rep $rep $cfg pid $PID hybrid-snapshot=$($CLI config get hybrid-snapshot | tail -1)"
    m() { $CLI info memory | grep "^$1:" | cut -d: -f2 | tr -d '\r'; }
    echo "$cfg,$rep,$($CLI dbsize),$(m used_memory),$(m used_memory_rss),$(m allocator_frag_bytes),$(m allocator_rss_bytes)" >> $MEM
    for P in ${PIPES:-1 200}; do
      if [ $P = 1 ]; then n=$NREQ1; nb=$((n / 2)); else n=$NREQ200; nb=$((n * 3 / 20)); fi   # fewer for the 8 KB values
      run_test $cfg $rep get100     $KEYS   $P $n  GET key:__rand_int__
      run_test $cfg $rep set100     $KEYS   $P $n  SET key:__rand_int__ $V100
      run_test $cfg $rep get8k      $BIGS   $P $nb GET big:__rand_int__
      run_test $cfg $rep set8k      $BIGS   $P $nb SET big:__rand_int__ $V8K
      run_test $cfg $rep hget_small $HASHES $P $n  HGET hash:__rand_int__ f3
      run_test $cfg $rep hset_small $HASHES $P $n  HSET hash:__rand_int__ f3 $V32
      run_test $cfg $rep hget_big   $FIELDS $P $n  HGET myhash element:__rand_int__
      run_test $cfg $rep hset_big   $FIELDS $P $n  HSET myhash element:__rand_int__ $V32
    done
    for P in ${PIPES:-1 200}; do   # last: it adds keys
      [ $P = 1 ] && nb=$((NREQ1 / 2)) || nb=$((NREQ200 * 3 / 20))
      run_test $cfg $rep set1k      $MIDS   $P $nb SET mid:__rand_int__ $V1K
    done
    echo "    moves $($CLI debug hybrid-snapshot stats 2>/dev/null | grep -a value_moves | tr -d '\r' | tr '\n' ' ')"
    stop
  done
done
echo "=== $(date +%T) CMDBENCH_DONE"
