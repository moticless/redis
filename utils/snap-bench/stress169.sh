#!/bin/bash
# stress169.sh <out> <W[:B]>...: waitstress S1 (1M keys x 64 B) and S2 (500k keys x 4000 B) at each
# window (buckets), once in the order given and once reversed. ":B" is a scan batch of B buckets,
# for a build that still has one. TREE: the tree to run (default ~/redis-head). Ends with STRESS169_DONE.
A=${TREE:-$HOME/redis-head}; cd $A/utils/snap-bench; OUT=$1; shift
export STRESS_DIR=/mnt/bench
pairs=("$@"); n=${#pairs[@]}
for pass in 1 2; do
  for i in $(seq 0 $((n - 1))); do
    [ $pass = 1 ] && wb=${pairs[$i]} || wb=${pairs[$((n - 1 - i))]}
    W=${wb%:*}; B=""; case $wb in *:*) B=${wb#*:} ;; esac
    for s in "s1 1000000 40 64" "s2 500000 30 4000"; do
      read tag keys saves val <<< "$s"
      name=$tag-w${W}${B:+b$B}
      setup='$C debug hybrid-snapshot window-buckets '$W' > /dev/null'
      [ -n "$B" ] && setup=$setup'; $C debug hybrid-snapshot scan-batch '$B' > /dev/null'
      EXTRA_SETUP=$setup ./waitstress.sh $A $name $keys $saves 16 $val
      cat $HOME/ws-$name.txt >> $OUT; rm -f $HOME/ws-$name.txt $STRESS_DIR/waitstress/$name.rdb   # the 4000 B dumps are 2 GB each
    done
  done
done
echo STRESS169_DONE >> $OUT
