# Tests for the findings of .mfiles/hybrid-snapshot-review.md (B1, B2, B3, B6,
# B7, B8). Each test states the behaviour the spec promises; a test that fails
# confirms its finding. Run:
#   ./runtest --single unit/hybrid_snapshot_review --config hybrid-snapshot yes
# B1 corrupts memory silently in a plain build: it fails under ASan
# (SANITIZER=address) or with -DDEBUG_ASSERTIONS.

proc rv_wait_started {} {
    wait_for_condition 100 50 {[s snap_save_in_progress] == 1} else { fail "hybrid save not started" }
}

proc rv_wait_done {} {
    wait_for_condition 600 100 {
        [s rdb_bgsave_in_progress] == 0 && [s aof_rewrite_in_progress] == 0 && [s snap_save_in_progress] == 0
    } else { fail "save did not finish" }
}

start_server {tags {"snapshot review external:skip"} overrides {hybrid-snapshot yes save "" appendonly no}} {
    # B1: hybsnapOverlayFreeOriginal frees an original whatever its refcount.
    # SET leaves the dict's kvobj in the queued command's argv (refcount 2)
    # until the end of EXEC; a later statement overlays its bucket and a grant
    # writes the bucket back, freeing the original under the argv.
    test {B1: EXEC of SETs across window grants does not free a kvobj the queued argv still holds} {
        set n 1000
        # the EXEC outlasts the scan (1000 keys at 5 ms each), so every bucket
        # is written ahead of the thread, then inside its window, then passed
        set rounds 70
        for {set i 0} {$i < $n} {incr i} { r set [format k%04d $i] [format init%04d $i] }
        r debug snap-window-buckets 16
        r config set rdb-key-save-delay 5000
        set rd [redis_deferring_client]
        $rd multi
        set queued 1
        for {set j 0} {$j < $rounds} {incr j} {
            for {set i 0} {$i < $n} {incr i} { $rd set [format k%04d $i] [format r%02dv%04d $j $i]; incr queued }
            $rd debug sleep 0.1
            incr queued
        }
        for {set i 0} {$i < $queued} {incr i} { $rd read }
        r bgsave
        rv_wait_started
        $rd exec
        set res [$rd read]
        assert_equal [expr {$queued - 1}] [llength $res]
        set clones [s snap_save_overlay_clones]
        set grants [s snap_save_window_grants]
        r config set rdb-key-save-delay 0
        rv_wait_done
        r debug snap-window-buckets 2048
        # the scenario was reached: buckets were overlayed during the EXEC (with
        # grants between statements, hi also moved inside it: the failing case)
        puts "B1: $clones keys cloned, $grants grants inside the EXEC"
        assert {$clones > 0}
        # churn the allocator over the freed headers, then check every key
        for {set i 0} {$i < 3000} {incr i} { r set [format n%04d $i] [format new%05d $i] }
        assert_equal PONG [r ping]
        for {set i 0} {$i < $n} {incr i} {
            assert_equal [format r%02dv%04d [expr {$rounds - 1}] $i] [r get [format k%04d $i]]
        }
        for {set i 0} {$i < 3000} {incr i} { assert_equal [format new%05d $i] [r get [format n%04d $i]] }
        $rd close
        r flushall
    } {OK} {needs:debug}

    # B2: a key added to an empty bucket inside the window sits in an overlayed
    # bucket with no originals; kvsoScan emits those only with the last batch,
    # and the write-back moves the key behind the cursor before that.
    test {B2: SCAN returns every key that exists from its first call to its last, across a write-back} {
        r debug populate 3000
        r config set rdb-key-save-delay 1000000
        r bgsave
        rv_wait_started
        after 500
        for {set i 0} {$i < 1000} {incr i} { r set new:$i v }
        set overlayed [s snap_save_side_entries]
        set res [r scan 0 count 1500]
        set cur [lindex $res 0]
        set seen [lindex $res 1]
        assert {$cur != 0}
        r config set rdb-key-save-delay 0
        rv_wait_done
        while {$cur != 0} {
            set res [r scan $cur count 1500]
            set cur [lindex $res 0]
            lappend seen {*}[lindex $res 1]
        }
        set new {}
        foreach k $seen { if {[string match new:* $k]} { dict set new $k 1 } }
        r flushall
        assert {$overlayed > 0}
        assert_equal 1000 [dict size $new]
    } {} {needs:debug}

    # B6: beforeSleep closes the write section at its top; the fast expire
    # cycle runs after that and opens one, and without a loaded module nothing
    # closes it before the poll, so the scan thread stays capped while the
    # server sleeps. Its stall time must be bounded by the time the server
    # spent expiring keys.
    test {B6: with no client traffic the scan thread stalls no longer than the active expire cycle runs} {
        r config set hz 10
        r debug populate 400000
        r debug set-active-expire 0
        for {set i 0} {$i < 200000} {incr i 50} {
            set pipe {}
            for {set j $i} {$j < $i + 50} {incr j} { lappend pipe key:$j }
            foreach k $pipe { r pexpire $k 1 }
        }
        after 50
        set cpu0 [s expire_cycle_cpu_milliseconds]
        r config set rdb-key-save-delay 20
        r bgsave
        rv_wait_started
        r debug set-active-expire 1
        # no keyspace command from here on: only INFO polling
        wait_for_condition 600 100 {
            [s rdb_bgsave_in_progress] == 0 && [s snap_save_in_progress] == 0
        } else { fail "save did not finish" }
        set stall_ms [s snap_save_scan_stall_ms]
        set stalls [s snap_save_scan_stalls]
        set cpu_ms [expr {[s expire_cycle_cpu_milliseconds] - $cpu0}]
        set expired [s expired_keys]
        r config set rdb-key-save-delay 0
        r flushall
        puts "B6: scan stalls $stalls, stalled $stall_ms ms, expire cycle cpu $cpu_ms ms, expired $expired"
        assert {$stall_ms <= 2 * $cpu_ms + 100}
    } {} {needs:debug}

    # B8: a replica that asked for an uncompressed RDB gets LZF strings for the
    # keys the main thread emits ahead (it reads the live rdbcompression).
    test {B8: a diskless full sync with rdb-no-compress has no compressed string, emit-ahead included} {
        r config set repl-diskless-sync yes
        r config set repl-diskless-sync-delay 0
        r config set rdbcompression yes
        set nkeys 2000
        set val [string repeat a 200]
        for {set i 0} {$i < $nkeys} {incr i} { r set key:$i $val }
        r config set rdb-key-save-delay 1000
        r debug snap-window-buckets 16   ;# the table is small: keep most of it ahead of the thread
        set s [socket [srv 0 host] [srv 0 port]]
        fconfigure $s -translation binary -blocking 1
        puts -nonewline $s "*3\r\n\$8\r\nREPLCONF\r\n\$15\r\nrdb-no-compress\r\n\$1\r\n1\r\n"
        flush $s
        assert_equal "+OK" [string trim [gets $s]]
        puts -nonewline $s "*3\r\n\$5\r\nPSYNC\r\n\$1\r\n?\r\n\$2\r\n-1\r\n"
        flush $s
        rv_wait_started
        # overwrite keys ahead of the scan thread: each is emitted first, on the main thread
        # (the counter reads 0 once the save ends: keep the highest value seen)
        set emitted 0
        for {set i [expr {$nkeys - 1}]} {$i >= 0} {incr i -1} {
            r set key:$i other
            if {$i % 50 == 0} { set e [s snap_save_main_keys]; if {$e > $emitted} { set emitted $e } }
        }
        r config set rdb-key-save-delay 0
        fconfigure $s -blocking 0
        set data ""
        # read the whole payload: "$<len>\r\n" and len bytes, or "$EOF:<40 byte mark>\r\n", the RDB, the mark again
        set deadline [expr {[clock milliseconds] + 30000}]
        set complete 0
        while {[clock milliseconds] < $deadline} {
            append data [read $s]
            if {[regexp -indices {\$([0-9]+)\r\n} $data hdr] && [regexp {\$([0-9]+)\r\n} $data -> len] &&
                [string length $data] >= [lindex $hdr 1] + 1 + $len} { set complete 1; break }
            if {[regexp {\$EOF:([0-9a-f]{40})\r\n} $data -> mark] &&
                [string last $mark $data] > [string first $mark $data]} { set complete 1; break }
            after 20
        }
        assert {$complete}
        close $s
        rv_wait_done
        r debug snap-window-buckets 2048
        r flushall
        # every fork-instant value is 200 'a': uncompressed, each appears literally in the stream
        set plain [regexp -all $val $data]
        puts "B8: $emitted keys emitted ahead, $plain of $nkeys values uncompressed in the stream ([string length $data] bytes)"
        assert {$emitted > 0}
        assert_equal $nkeys $plain
    } {} {needs:debug}
}

start_server {tags {"snapshot review external:skip"} overrides {hybrid-snapshot yes save "" appendonly yes auto-aof-rewrite-percentage 0}} {
    # B3: the hard mark ends the child with SIGUSR1, which the AOF done handler
    # whitelists, and hybsnapOnChildEnd sets the failure status for RDB only.
    test {B3: a hybrid AOF rewrite aborted at the hard mark is reported as failed} {
        wait_for_condition 100 50 {[s aof_rewrite_in_progress] == 0} else { fail "initial rewrite did not finish" }
        r debug populate 20000 filler 60
        r config set hybrid-snapshot-max-retained-bytes 8192
        r config set rdb-key-save-delay 5000
        set aborts0 [s snap_hard_mark_aborts]
        r bgrewriteaof
        rv_wait_started
        for {set i 0} {$i < 3000} {incr i} { r set filler:$i [string repeat g 60] }
        rv_wait_done
        set aborts [expr {[s snap_hard_mark_aborts] - $aborts0}]
        set status [s aof_last_bgrewrite_status]
        puts "B3: hard mark aborts $aborts, aof_last_bgrewrite_status $status"
        assert_equal 1 $aborts
        assert_equal err $status
    } {} {needs:debug}

    # The consequence: nothing backs an automatic rewrite off, so under a write
    # load that crosses the mark it restarts on every cron tick.
    test {B3: an automatic rewrite that keeps hitting the hard mark is not restarted on every cron tick} {
        r config set auto-aof-rewrite-min-size 1
        r config set auto-aof-rewrite-percentage 1
        set aborts0 [s snap_hard_mark_aborts]
        set saves0 [s snap_saves]
        set t0 [clock milliseconds]
        set i 0
        while {[clock milliseconds] - $t0 < 5000} {
            r set filler:[expr {$i % 20000}] [string repeat h 60]
            incr i
        }
        set aborts [expr {[s snap_hard_mark_aborts] - $aborts0}]
        set saves [expr {[s snap_saves] - $saves0}]
        r config set auto-aof-rewrite-percentage 0
        r config set hybrid-snapshot-max-retained-bytes 256mb
        r config set rdb-key-save-delay 0
        rv_wait_done
        puts "B3: in 5 s of writes: $saves hybrid rewrites started, $aborts aborted at the hard mark"
        assert {$saves <= 5}
    } {} {needs:debug}
}

start_server {tags {"snapshot review modules external:skip"} overrides {hybrid-snapshot yes save ""}} {
    # B7: HEXPIRE converts a listpack hash to LISTPACK_EX through
    # listpackExCreate(), which allocates in the arena, with no placement call
    # after it. A key with module metadata is serialized by the child, which
    # does not map the arena.
    # needs the arena: sanitizer and MALLOC=libc builds have none
    if {[s snap_hybrid_arena_available] == 1} {
        test {B7: a hash with module key metadata that gets a field TTL stays out of the arena and is saved} {
            r module load [file normalize tests/modules/test_keymeta.so]
            r debug enable-keymeta-runtime-registration 1
            r keymeta.register SNPM 1 KEEPONCOPY:KEEPONRENAME:ALLOWIGNORE:RDBLOAD:RDBSAVE
            r hset km:hash f1 v1 f2 v2
            r keymeta.set SNPM km:hash meta
            r hexpire km:hash 100000 fields 1 f1
            assert_equal listpackex [r object encoding km:hash]
            r debug populate 1000
            set st [dict create {*}[r debug snap-placement]]
            puts "B7: placement $st"
            r bgsave
            rv_wait_done
            set status [s rdb_last_bgsave_status]
            puts "B7: rdb_last_bgsave_status $status"
            assert_equal ok $status
            assert_equal 0 [dict get $st violations]
            r debug reload nosave
            assert_equal meta [r keymeta.get SNPM km:hash]
        } {} {needs:debug}
    }
}
