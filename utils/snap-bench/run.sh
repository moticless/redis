#!/bin/bash
# Start each binary with identical flags (pinned to cores 0-7), run bench.py (snapload.py traffic), stop it.
#   run.sh <csv> [rates] [datasets] [scale] [reps]
# CFGS env: space-separated subset of "base up up-1ch up-nocomp hybrid hybrid-r<N> hybrid-off hybrid-nocomp hybrid-q16 hybrid-q2 hybrid-1ch hybrid-before hybrid2 hybrid3 hybrid-w<W>b<B>[q<M>] valkey-fork valkey-forkless yinon-fork yinon-hybrid yinon-forkless"
# Parity: small-value cap pinned to 4096 B on both POCs (ours hybrid-snapshot-nofork-max-bytes, theirs forkless-string-max);
# retained-memory budgets left at each POC's default (ours 64 MB retained limit, theirs unlimited) and recorded in the CSV.
cd "$(dirname "$0")"
CSV=${1:-res.csv}; RATES=${2:-0,20000}; DATASETS=${3:-small,mixed,big}; SCALE=${4:-1.0}; REPS=${5:-1}
PORT=7600; D=${BENCH_DIR:-/dev/shm/snap-bench-runs}; mkdir -p "$D"   # tmpfs: save time must not measure disk writeback
DUMP=${DUMP_DIR:-$D}; mkdir -p "$DUMP"   # where the server writes its dump (DUMP_DIR on a disk: a child slower than the writes)
SERVER_CPUS=${SERVER_CPUS:-0-7}   # server, its threads and its fork child (affinity is inherited); e.g. SERVER_CPUS=0 for one core
LOAD_CPUS=${LOAD_CPUS:-8-15}      # snapload.py, bench.py and its probes
HOT=${HOT:-1.0}                   # fraction of each class's keys the writes hit (bench.py --hot)
COOL=${COOL:-0}                   # thermal gate: wait before each cell until the package is below this many C (0 = off)
SYNC=${SYNC:-0}                   # 1: measure a diskless full sync to a fresh replica (same binary, on LOAD_CPUS) instead of a BGSAVE
SYNC_REPLICA_ARGS=${SYNC_REPLICA_ARGS:-}   # extra flags for the replica (e.g. "--dual-channel-replication-enabled yes" for valkey)
ASM=${ASM:-0}                     # 1: measure an atomic slot migration of ASM_SLICE of the slots to a second cluster node (same binary and flags, on LOAD_CPUS) instead of a BGSAVE
ASM_SLICE=${ASM_SLICE:-0.05}      # fraction of the 16384 slots migrated per cell
BASE=${BASE:-/tmp/redis-base/src/redis-server}        # stock 0c1c74706 (M1 baseline)
UP=${UP:-/tmp/redis-up/src/redis-server}              # stock upstream 0d6266f2d (current base)
HYB=${HYB:-/home/moti/git/redis-bgsave/src/redis-server}
HYB_BEFORE=${HYB_BEFORE:-/tmp/redis-hyb-before/src/redis-server}   # our branch before the change under test (A/B runs)
HYB2=${HYB2:-/tmp/redis-hyb2/src/redis-server}                     # a second build of our branch (A/B/C runs)
HYB3=${HYB3:-/tmp/redis-hyb3/src/redis-server}                     # a third build of our branch
VALKEY=${VALKEY:-/tmp/valkey-bench/src/valkey-server} # valkey unstable (fork and forkless saves)
YINON=${YINON:-/home/moti/git/tmp/redis-yinon/src/redis-server} # teammate POC 1204d0970 (bgsave-mode fork|hybrid|forkless)
CLI=${CLI:-$(dirname "$HYB")/redis-cli}                 # any redis-cli
VALKEY_FORKLESS_ARGS=${VALKEY_FORKLESS_ARGS:---forkless-policy prefer-forkless}   # runs up to 43 (valkey 06d35aca6): --bgsave-default-method forkless

start() {  # start <name> <binary> [flags...]
  local name=$1 bin=$2; shift 2
  LAST_BIN=$bin; LAST_ARGS="$*"
  local cluster=()
  if [ "$ASM" = 1 ]; then rm -f "$D/$name-nodes.conf"; cluster=(--cluster-enabled yes --cluster-config-file "$D/$name-nodes.conf" --cluster-bus-port-protected-mode no --cluster-allow-replica-migration no); fi   # loopback only; an emptied node must stay a master
  taskset -c "$SERVER_CPUS" "$bin" --port $PORT --bind 127.0.0.1 --save "" --appendonly no --activedefrag no --disable-thp yes \
    --io-threads 1 --latency-monitor-threshold 5 --jemalloc-bg-thread yes --daemonize yes --enable-debug-command yes \
    --dir "$DUMP" --dbfilename "$name.rdb" --logfile "$D/$name.log" "$@" "${cluster[@]}" || return 1
  for i in $(seq 1 50); do $CLI -p $PORT ping 2>/dev/null | grep -q PONG && return 0; sleep 0.2; done
  return 1
}

for cfg in ${CFGS:-base hybrid}; do
  $CLI -p $PORT shutdown nosave >/dev/null 2>&1; sleep 1; rm -f "$DUMP/$cfg.rdb"
  case $cfg in
    base)            start base "$BASE" ;;
    up)              start up "$UP" ;;
    hybrid)          start hybrid "$HYB" --hybrid-snapshot yes ;;
    hybrid-cap64k)   start hybrid-cap64k "$HYB" --hybrid-snapshot yes --hybrid-snapshot-nofork-max-bytes 65536 ;;   # listpacks up to their encoding limit go to the scan thread
    hybrid-w[0-9]*)   # hybrid-w<W>[b<B>][q<M>]: a window of W buckets, a queue bound of M MB; b<B> is a scan batch of B buckets, for a build that still has one
                     wb=${cfg#hybrid-w}; qarg=""
                     case $wb in *q*) qarg="--hybrid-snapshot-max-queued-bytes ${wb#*q}mb"; wb=${wb%q*} ;; esac
                     start $cfg "$HYB" --hybrid-snapshot yes $qarg &&
                       [ "$($CLI -p $PORT debug hybrid-snapshot window-buckets ${wb%b*})" = "${wb%b*}" ] &&
                       { [ "${wb%b*}" = "$wb" ] || [ "$($CLI -p $PORT debug hybrid-snapshot scan-batch ${wb#*b})" = "${wb#*b}" ]; } ;;
    hybrid-r[0-9]*)  start $cfg "$HYB" --hybrid-snapshot yes --hybrid-snapshot-max-retained-bytes ${cfg#hybrid-r}mb ;;   # hybrid-r<N>: a retained limit of N MB
    hybrid-off)      start hybrid-off "$HYB" --hybrid-snapshot no ;;   # our tree on its stock paths (for features upstream lacks, e.g. slot migration)
    hybrid-nocomp)   start hybrid-nocomp "$HYB" --hybrid-snapshot yes --rdbcompression no ;;   # where does the serializer's time go: LZF or the rest
    up-nocomp)       start up-nocomp "$UP" --rdbcompression no ;;
    hybrid-q16)      start hybrid-q16 "$HYB" --hybrid-snapshot yes --hybrid-snapshot-max-queued-bytes 16mb ;;
    hybrid-q2)       start hybrid-q2 "$HYB" --hybrid-snapshot yes --hybrid-snapshot-max-queued-bytes 2mb ;;
    hybrid-1ch)      start hybrid-1ch "$HYB" --hybrid-snapshot yes --repl-rdb-channel no ;;   # diskless sync on one connection (parent relays the child's pipe)
    up-1ch)          start up-1ch "$UP" --repl-rdb-channel no ;;
    hybrid-before)   start hybrid-before "$HYB_BEFORE" --hybrid-snapshot yes ;;
    hybrid2)         start hybrid2 "$HYB2" --hybrid-snapshot yes ;;
    hybrid3)         start hybrid3 "$HYB3" --hybrid-snapshot yes ;;
    valkey-fork)     start valkey-fork "$VALKEY" ;;
    valkey-forkless) start valkey-forkless "$VALKEY" --forkless-infrastructure-enabled yes $VALKEY_FORKLESS_ARGS ;;
    yinon-fork)      start yinon-fork "$YINON" --bgsave-mode fork ;;
    yinon-hybrid)    start yinon-hybrid "$YINON" --bgsave-mode hybrid --forkless-string-max 4096 ;;
    yinon-forkless)  start yinon-forkless "$YINON" --bgsave-mode forkless --forkless-string-max 4096 ;;
  esac || { echo "$cfg: server start failed (see $D/$cfg.log)"; continue; }
  echo "=== $(date +%T) $cfg $($CLI -p $PORT info server | grep -E '^redis_git_sha1|^redis_version|^valkey_version' | tr -d '\r' | tr '\n' ' ')"
  SYNC_ARGS=()
  if [ "$SYNC" = 1 ]; then SYNC_ARGS=(--sync-bin "$LAST_BIN" --sync-port $((PORT + 1)) --sync-replica-args "$SYNC_REPLICA_ARGS"); fi
  if [ "$ASM" = 1 ]; then SYNC_ARGS=(--asm-bin "$LAST_BIN" --asm-port $((PORT + 1)) --asm-slice "$ASM_SLICE" --asm-node-args "$LAST_ARGS"); fi
  taskset -c "$LOAD_CPUS" python3 bench.py run --name $cfg --port $PORT --csv "$CSV" --rates "$RATES" --datasets "$DATASETS" --scale "$SCALE" --reps "$REPS" --load-cpus "$LOAD_CPUS" --server-cpus "$SERVER_CPUS" --hot "$HOT" --cool-below "$COOL" --workdir "$D" --load-factor "${LOAD_FACTOR:-1.6}" "${SYNC_ARGS[@]}"
  $CLI -p $PORT shutdown nosave >/dev/null 2>&1; sleep 2
done
echo "=== $(date +%T) DONE -> $CSV"
