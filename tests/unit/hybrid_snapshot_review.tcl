# Tests for the findings of .mfiles/hybrid-snapshot-review.md (B1, B2, B3, B6,
# B7, B8). Each test states the behaviour the spec promises; a test that fails
# confirms its finding. Run:
#   ./runtest --single unit/hybrid_snapshot_review --config hybrid-snapshot yes
# B1 corrupts memory silently in a plain build: it fails under ASan
# (SANITIZER=address) or with -DDEBUG_ASSERTIONS.

proc rv_wait_started {} {
    wait_for_condition 100 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
}

proc rv_wait_done {} {
    wait_for_condition 600 100 {
        [s rdb_bgsave_in_progress] == 0 && [s aof_rewrite_in_progress] == 0 && [s hybrid_snapshot_save_in_progress] == 0
    } else { fail "save did not finish" }
}

start_server {tags {"snapshot review external:skip"} overrides {hybrid-snapshot yes save "" appendonly no}} {
    # B1: SET leaves the dict's kvobj in the queued command's argv (refcount 2)
    # until the end of EXEC. The overlay that freed it there is gone; the
    # scenario stays: every key is emitted ahead, then rewritten in one section.
    test {B1: EXEC of SETs across the scan window does not free a kvobj the queued argv still holds} {
        set n 1000
        # the EXEC outlasts the scan (1000 keys at 5 ms each): its first round
        # writes buckets ahead of the thread and inside its window
        set rounds 70
        for {set i 0} {$i < $n} {incr i} { r set [format k%04d $i] [format init%04d $i] }
        r debug hybrid-snapshot window-buckets 16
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
        r config set rdb-key-save-delay 0
        rv_wait_done
        r debug hybrid-snapshot window-buckets 512
        # the scenario was reached: the EXEC wrote buckets inside the thread's
        # window, and rewrote in place the keys it had emitted (the counters
        # outlive the save, which may end while the reply is parsed)
        set yields [expr {[hybsnap_stat hybrid_snapshot_save_window_pullbacks] + [hybsnap_stat hybrid_snapshot_save_window_waits]}]
        set inplace [hybsnap_stat hybrid_snapshot_last_save_inplace_writes]
        puts "B1: $yields writes inside the window, $inplace in-place writes during the EXEC"
        assert {$yields > 0 && $inplace > $n}
        # churn the allocator, then check every key
        for {set i 0} {$i < 3000} {incr i} { r set [format n%04d $i] [format new%05d $i] }
        assert_equal PONG [r ping]
        for {set i 0} {$i < $n} {incr i} {
            assert_equal [format r%02dv%04d [expr {$rounds - 1}] $i] [r get [format k%04d $i]]
        }
        for {set i 0} {$i < 3000} {incr i} { assert_equal [format new%05d $i] [r get [format n%04d $i]] }
        $rd close
        r flushall
    } {OK} {needs:debug}

    # B2: the overlay hid keys added inside the window from SCAN across a
    # write-back. It is gone; the scenario stays: SCAN over a frozen dict the
    # save releases between two calls.
    test {B2: SCAN returns every key that exists from its first call to its last, across the end of a save} {
        r debug populate 3000
        r config set rdb-key-save-delay 1000000
        r bgsave
        rv_wait_started
        after 500
        for {set i 0} {$i < 1000} {incr i} { r set new:$i v }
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
        # (the save takes about 60 seconds when the whole suite runs in parallel)
        wait_for_condition 3000 100 {
            [s rdb_bgsave_in_progress] == 0 && [s hybrid_snapshot_save_in_progress] == 0
        } else { fail "save did not finish" }
        set stall_ms [hybsnap_stat hybrid_snapshot_save_scan_stall_ms]
        set stalls [hybsnap_stat hybrid_snapshot_save_scan_stalls]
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
        r debug hybrid-snapshot window-buckets 16   ;# the table is small: keep most of it ahead of the thread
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
            if {$i % 50 == 0} { set e [hybsnap_stat hybrid_snapshot_save_main_keys]; if {$e > $emitted} { set emitted $e } }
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
        r debug hybrid-snapshot window-buckets 512
        r flushall
        # every fork-instant value is 200 'a': uncompressed, each appears literally in the stream
        set plain [regexp -all $val $data]
        puts "B8: $emitted keys emitted ahead, $plain of $nkeys values uncompressed in the stream ([string length $data] bytes)"
        assert {$emitted > 0}
        assert_equal $nkeys $plain
    } {} {needs:debug}
}

start_server {tags {"snapshot review external:skip"} overrides {hybrid-snapshot yes save "" appendonly yes auto-aof-rewrite-percentage 0}} {
    # B3: the retained limit ends the child with SIGUSR1, which the AOF done handler
    # whitelists, and nothing kept an automatic rewrite from starting again on
    # every cron tick. With B4's fallback the rewrite runs again once, as the
    # classic child.
    test {B3: a hybrid AOF rewrite aborted at the retained limit runs again as a classic rewrite} {
        wait_for_condition 100 50 {[s aof_rewrite_in_progress] == 0} else { fail "initial rewrite did not finish" }
        r debug populate 3000 filler 60
        r config set hybrid-snapshot-max-retained-bytes 8192
        # Slow enough for the writes below to cross the mark before the scan
        # thread forwards them at its first window boundary (about 1500 keys,
        # 3 s), in a sanitizer build too. The classic rewrite that follows
        # sleeps it per key as well: 6 s at most, less once it is set to 0 below.
        r config set rdb-key-save-delay 2000
        set aborts0 [s hybrid_snapshot_retained_limit_aborts]
        set fallbacks0 [s hybrid_snapshot_retained_limit_fallbacks]
        set rewrites0 [s aof_rewrites]
        r bgrewriteaof
        rv_wait_started
        for {set i 0} {$i < 3000} {incr i} { r set filler:$i [string repeat g 60] }
        wait_for_condition 200 50 {[s hybrid_snapshot_retained_limit_aborts] > $aborts0} else { fail "no retained limit abort" }
        r config set rdb-key-save-delay 0
        wait_for_condition 100 50 {[s hybrid_snapshot_retained_limit_fallbacks] == $fallbacks0 + 1} else { fail "no classic rewrite replaced the aborted one" }
        rv_wait_done
        set aborts [expr {[s hybrid_snapshot_retained_limit_aborts] - $aborts0}]
        set status [s aof_last_bgrewrite_status]
        puts "B3: retained limit aborts $aborts, aof_last_bgrewrite_status $status, [expr {[s aof_rewrites] - $rewrites0}] rewrites started"
        r config set rdb-key-save-delay 500   ;# for the next test
        assert_equal 1 $aborts
        assert_equal ok $status
        assert_equal 2 [expr {[s aof_rewrites] - $rewrites0}]
        r debug loadaof
        assert_equal [string repeat g 60] [r get filler:2999]
    } {} {needs:debug}

    # The consequence was: nothing backs an automatic rewrite off, so under a
    # write load that crosses the mark it restarts on every cron tick. Now the
    # aborted rewrite is replaced by one classic rewrite.
    test {B3: an automatic rewrite that keeps hitting the retained limit is not restarted on every cron tick} {
        r config set auto-aof-rewrite-min-size 1
        r config set auto-aof-rewrite-percentage 1
        set aborts0 [s hybrid_snapshot_retained_limit_aborts]
        set saves0 [s hybrid_snapshot_saves]
        set t0 [clock milliseconds]
        set i 0
        while {[clock milliseconds] - $t0 < 5000} {
            r set filler:[expr {$i % 20000}] [string repeat h 60]
            incr i
        }
        set aborts [expr {[s hybrid_snapshot_retained_limit_aborts] - $aborts0}]
        set saves [expr {[s hybrid_snapshot_saves] - $saves0}]
        r config set auto-aof-rewrite-percentage 0
        r config set hybrid-snapshot-max-retained-bytes 256mb
        r config set rdb-key-save-delay 0
        rv_wait_done
        puts "B3: in 5 s of writes: $saves hybrid rewrites started, $aborts aborted at the retained limit"
        assert {$saves <= 5}
    } {} {needs:debug}
}

start_server {tags {"snapshot review external:skip"} overrides {hybrid-snapshot yes save "" appendonly yes auto-aof-rewrite-percentage 0 hz 1 dynamic-hz no}} {
    # The classic fallback is for a child the cron reaped. AOF turned off
    # between the abort and the next cron tick (hz 1) reaps the child itself:
    # a classic rewrite used to start with AOF off.
    test {AOF turned off right after a retained limit abort: no classic rewrite replaces the aborted one} {
        wait_for_condition 100 50 {[s aof_rewrite_in_progress] == 0} else { fail "initial rewrite did not finish" }
        r debug populate 3000 filler 60
        r config set hybrid-snapshot-max-retained-bytes 8192
        r config set rdb-key-save-delay 2000
        set aborts0 [s hybrid_snapshot_retained_limit_aborts]
        set fallbacks0 [s hybrid_snapshot_retained_limit_fallbacks]
        set rewrites0 [s aof_rewrites]
        r bgrewriteaof
        rv_wait_started
        set rd [redis_deferring_client]
        for {set i 0} {$i < 3000} {incr i} { $rd set filler:$i [string repeat g 60] }
        wait_for_condition 2000 10 {[s hybrid_snapshot_retained_limit_aborts] > $aborts0} else { fail "no retained limit abort" }
        # In one step: is the aborted child still there, and AOF off.
        r multi
        r info
        r config set appendonly no
        set info [lindex [r exec] 0]
        set in_window [expr {[getInfoProperty $info aof_rewrite_in_progress] == 1 &&
                             [getInfoProperty $info hybrid_snapshot_retained_limit_fallbacks] == $fallbacks0}]
        r config set rdb-key-save-delay 0
        for {set i 0} {$i < 3000} {incr i} { $rd read }
        $rd close
        if {$in_window} {
            for {set i 0} {$i < 40} {incr i} {   ;# two cron ticks
                assert_equal 0 [s aof_rewrite_in_progress]
                after 50
            }
            assert_equal $fallbacks0 [s hybrid_snapshot_retained_limit_fallbacks]
            assert_equal 1 [expr {[s aof_rewrites] - $rewrites0}]
        } else {
            puts "the cron reaped the aborted child before AOF was turned off: not checked"
        }
        assert_equal 0 [s aof_enabled]
    } {} {needs:debug}
}

start_server {tags {"snapshot review modules external:skip"} overrides {hybrid-snapshot yes save ""}} {
    # B7: HEXPIRE converts a listpack hash to LISTPACK_EX through
    # listpackExCreate(), which allocates in the arena, with no placement call
    # after it. A key with module metadata is serialized by the child, which
    # does not map the arena.
    # needs the arena: sanitizer and MALLOC=libc builds have none
    if {[s hybrid_snapshot_arena_available] == 1} {
        test {B7: a hash with module key metadata that gets a field TTL stays out of the arena and is saved} {
            r module load [file normalize tests/modules/test_keymeta.so]
            r debug enable-keymeta-runtime-registration 1
            r keymeta.register SNPM 1 KEEPONCOPY:KEEPONRENAME:ALLOWIGNORE:RDBLOAD:RDBSAVE
            r hset km:hash f1 v1 f2 v2
            r keymeta.set SNPM km:hash meta
            r hexpire km:hash 100000 fields 1 f1
            assert_equal listpackex [r object encoding km:hash]
            r debug populate 1000
            set st [dict create {*}[r debug hybrid-snapshot placement]]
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

start_server {tags {"snapshot review external:skip"} overrides {hybrid-snapshot yes save "" appendonly no}} {
    # B4: while the child is busy inside one value it does not read its pipe.
    # The scan thread fills its queue to hybrid-snapshot-max-queued-bytes and
    # waits there, so it no longer takes what the main thread emits ahead; that
    # only grows, and it counts toward hybrid-snapshot-max-retained-bytes. The
    # hybrid save then aborts at the retained limit; the same save must run again
    # as the classic child, not be reported as failed. A stopped child stands in for a child inside a multi-GB value; the
    # two limits are scaled down (1 MB and 4 MB for 100 MB and 256 MB).
    test {B4: writes while the child is busy inside one value do not fail the save: a classic save replaces it} {
        r flushall
        r config set rdbcompression no
        r debug populate 200000 b4 100
        r config set hybrid-snapshot-max-queued-bytes 1mb
        r config set hybrid-snapshot-max-retained-bytes 4mb
        r config set rdb-key-save-delay 20   ;# time to stop the child before the scan ends
        set aborts0 [s hybrid_snapshot_retained_limit_aborts]
        set fallbacks0 [s hybrid_snapshot_retained_limit_fallbacks]
        r bgsave
        rv_wait_started
        set child [get_child_pid 0]
        exec kill -STOP $child
        # Observe while the child is stopped, assert after it is continued.
        set filled 0
        for {set n 0} {$n < 300 && !$filled} {incr n} {
            after 50
            if {[s hybrid_snapshot_save_queued_bytes] >= 1000000} { set filled 1 }
        }
        set queued0 [s hybrid_snapshot_save_queued_bytes]
        set main0 [hybsnap_stat hybrid_snapshot_save_main_keys]
        # one write to each of 100k distinct keys, most of them not saved yet
        set rd [redis_deferring_client]
        set written 0; set refused 0
        for {set base 0} {$base < 100000} {incr base 1000} {
            for {set i $base} {$i < $base + 1000} {incr i} { $rd set b4:$i [string repeat w 100] }
            for {set i $base} {$i < $base + 1000} {incr i} {
                if {[catch {$rd read}]} { incr refused } else { incr written }
            }
        }
        $rd close
        set queued1 [s hybrid_snapshot_save_queued_bytes]
        set main1 [hybsnap_stat hybrid_snapshot_save_main_keys]
        set running [s hybrid_snapshot_save_in_progress]
        set digest [debug_digest]
        exec kill -CONT $child
        r config set rdb-key-save-delay 0
        set aborts [expr {[s hybrid_snapshot_retained_limit_aborts] - $aborts0}]
        if {$aborts} {
            wait_for_condition 100 50 {[s hybrid_snapshot_retained_limit_fallbacks] == $fallbacks0 + 1} else { fail "no classic save replaced the aborted one" }
        }
        rv_wait_done
        set fallbacks [expr {[s hybrid_snapshot_retained_limit_fallbacks] - $fallbacks0}]
        set status [s rdb_last_bgsave_status]
        r config set hybrid-snapshot-max-queued-bytes 100mb
        r config set hybrid-snapshot-max-retained-bytes 256mb
        r config set rdbcompression yes
        puts "B4: queue filled $filled ($queued0 bytes); after $written writes ($refused refused): queued $queued1, [expr {$main1 - $main0}] keys emitted by the main thread, save running $running; retained limit aborts $aborts, classic fallbacks $fallbacks, rdb_last_bgsave_status $status"
        assert_equal 1 $filled
        assert_equal 0 $refused
        assert_equal $aborts $fallbacks
        assert_equal ok $status
        # the file is the classic save's: it holds the dataset as it was when the writes ended
        r debug reload nosave
        assert_equal $digest [debug_digest]
    } {} {needs:debug}

    # A long script emits every key it writes ahead of the scan thread, far
    # more than the mark in total. The thread waits at hi for the script to
    # end and keeps forwarding the main thread's queue: the save is not aborted.
    test {A long script that emits more than the retained limit during a save does not abort it} {
        r flushall
        r debug populate 400000 ls 100
        set ref [debug_digest]
        r config set hybrid-snapshot-max-retained-bytes 16mb   ;# the script emits about 50 MB
        r config set rdb-key-save-delay 200   ;# the scan outlasts the script
        set aborts0 [s hybrid_snapshot_retained_limit_aborts]
        set saves0 [s hybrid_snapshot_saves]
        r bgsave
        rv_wait_started
        r eval {
            for i = 0, 399999 do redis.call('set', 'ls:' .. i, string.rep('s', 100)) end
            return 1
        } 0
        set emitted [hybsnap_stat hybrid_snapshot_save_main_keys]
        set running [s hybrid_snapshot_save_in_progress]   ;# the counter is the running save's
        r config set rdb-key-save-delay 0
        rv_wait_done
        set status [s rdb_last_bgsave_status]
        set peak [s hybrid_snapshot_last_save_retained_peak]
        set aborts [expr {[s hybrid_snapshot_retained_limit_aborts] - $aborts0}]
        r config set hybrid-snapshot-max-retained-bytes 256mb
        puts "long script: $emitted keys emitted by the main thread, retained peak $peak (as seen at the end of an event loop iteration), mark 16mb; aborts $aborts, rdb_last_bgsave_status $status"
        if {$running} { assert {$emitted > 300000} }
        assert_equal 0 $aborts
        assert_equal [expr {$saves0 + 1}] [s hybrid_snapshot_saves]
        assert_equal ok $status
        # the file is the hybrid save's: the dataset as it was at the fork instant
        r debug reload nosave
        assert_equal $ref [debug_digest]
    } {} {needs:debug}
}
