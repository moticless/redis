start_server {tags {"snapshot"} overrides {hybrid-snapshot yes}} {
    test {hybrid-snapshot-small-max-bytes: default value and CONFIG SET with units} {
        assert_equal 4096 [lindex [r config get hybrid-snapshot-small-max-bytes] 1]
        r config set hybrid-snapshot-small-max-bytes 8kb
        assert_equal 8192 [lindex [r config get hybrid-snapshot-small-max-bytes] 1]
        r config set hybrid-snapshot-small-max-bytes 64kb
        assert_error {*must be between 0 and 65536*} {r config set hybrid-snapshot-small-max-bytes 65537}
        r config set hybrid-snapshot-small-max-bytes 4096
        assert_equal 4096 [lindex [r config get hybrid-snapshot-small-max-bytes] 1]
    }

    test {INFO memory exposes hybrid arena stats} {
        set info [r info memory]
        assert_match {*allocator_allocated_hybrid_arena:*} $info
        assert_match {*allocator_active_hybrid_arena:*} $info
        assert_match {*allocator_resident_hybrid_arena:*} $info
        assert_match {*allocator_frag_bytes_hybrid_arena:*} $info
        assert_match {*hybrid_snapshot_arena_available:*} $info
        # On Linux + jemalloc the arena must be available, and once it holds
        # keys its resident figure is a real number (the per-arena stats read
        # jemalloc's stats.arenas.<i>.resident).
        if {[string match {*jemalloc*} [s mem_allocator]] && $::tcl_platform(os) eq "Linux"} {
            assert_equal 1 [s hybrid_snapshot_arena_available]
            r debug populate 1000 resident 100
            after 1100   ;# the figures are sampled by cron, once a second
            assert {[s allocator_resident_hybrid_arena] > 0}
            assert {[s allocator_resident_hybrid_arena] >= [s allocator_active_hybrid_arena]}
        }
    }

    # The layouts of type/string.tcl's embedded key strings test, with the 4
    # epoch bytes: always with epoch-prealloc yes; with no, only when the size
    # class has 4 bytes to spare. An EMBSTR value gives them up from its slack.
    if {[string match {*jemalloc*} [s mem_allocator]] && [s arch_bits] == 64} {
        test {MEMORY USAGE and the value's slack of embedded key strings with a save epoch (epoch-prealloc yes and no)} {
            proc snap_expected_mem {key val with_expire mem val_avail} {
                r del $key
                r set $key $val
                if {$with_expire} { r expire $key 5678315 }
                assert_equal $mem [r memory usage $key]
                assert_equal "key_sds_len:4, key_sds_avail:0, key_zmalloc: $mem, val_sds_len:[string length $val], val_sds_avail:$val_avail, val_zmalloc: 0" [r debug sdslen $key]
            }
            r config set hybrid-snapshot-epoch-prealloc yes
            snap_expected_mem x234 y2345 0 40 4            ;# 32 + 4: the next class
            snap_expected_mem x234 y23456 0 40 3           ;# 33 + 4
            snap_expected_mem x234 y234561234567 0 48 4    ;# 40 + 4: the next class
            snap_expected_mem x234 y234561234567 1 56 4    ;# 48 + 4: the next class
            r config set hybrid-snapshot-epoch-prealloc no
            snap_expected_mem x234 y2345 0 32 0            ;# no room: no epoch
            snap_expected_mem x234 y23456 0 40 3           ;# 7 to spare: the epoch takes 4
            snap_expected_mem x234 y234561234567 0 40 0
            snap_expected_mem x234 y234561234567 1 48 0
            assert_equal OK [r config set hybrid-snapshot-epoch-prealloc yes]
        } {} {needs:debug}
    }
}

proc snap_placement {{db ""}} {
    if {$db eq ""} { return [dict create {*}[r debug hybrid-snapshot placement]] }
    return [dict create {*}[r debug hybrid-snapshot placement $db]]
}

# The hybrid save path runs with or without the hybrid arena (sanitizer
# builds use libc and have no arena); placement checks only make sense with it.
proc snap_arena_available {} { expr {[s hybrid_snapshot_arena_available] == 1} }
proc snap_arena_test {name body} {
    if {[snap_arena_available]} { uplevel 1 [list test $name $body] }
}
proc snap_assert_placement_clean {} {
    if {![snap_arena_available]} return
    set st [snap_placement]
    if {[dict get $st violations] || [dict get $st headers_outside] ||
        [dict get $st drift_nofork_outside] || [dict get $st drift_fork_inside]} {
        fail "placement: $st; drifting keys: [r debug hybrid-snapshot drift]"
    }
}

# The test suite's default configuration lifts this refusal (hybrid-snapshot-allow-no-arena yes).
start_server {tags {"snapshot"} overrides {hybrid-snapshot-allow-no-arena no hybrid-snapshot yes}} {
    test {hybrid-snapshot is refused on a build without the hybrid arena} {
        if {[snap_arena_available]} {
            assert_equal {hybrid-snapshot yes} [r config get hybrid-snapshot]
        } else {
            assert_equal {hybrid-snapshot no} [r config get hybrid-snapshot]
            verify_log_message 0 "*hybrid-snapshot yes is ignored*" 0
            assert_error {*needs the hybrid arena*} {r config set hybrid-snapshot yes}
            assert_equal {hybrid-snapshot no} [r config get hybrid-snapshot]
            r bgsave
            waitForBgsave r
            assert_equal 0 [s hybrid_snapshot_saves]
        }
    }
}

start_server {tags {"snapshot placement"} overrides {hybrid-snapshot yes save "" repl-diskless-sync no}} {
    if {1} {
        r config set hybrid-snapshot-small-max-bytes 4096

        proc populate_all_types {} {
            r flushall
            r set str:small "hello"
            r set str:embstr [string repeat x 30]
            r set str:raw [string repeat x 200]
            r set str:big [string repeat x 10000]
            r set str:int 12345
            r hset hash:lp f1 v1 f2 v2
            r hset hash:lpex f1 v1 f2 v2
            r hexpire hash:lpex 100000 FIELDS 1 f1
            for {set i 0} {$i < 600} {incr i} { r hset hash:ht f$i v$i }
            r sadd set:intset 1 2 3 4 5
            r sadd set:lp a b c
            for {set i 0} {$i < 600} {incr i} { r sadd set:ht m$i }
            r zadd zset:lp 1 a 2 b
            for {set i 0} {$i < 300} {incr i} { r zadd zset:sl $i m$i }
            r rpush list:lp a b c
            for {set i 0} {$i < 2000} {incr i} { r rpush list:ql [string repeat y 100] }
            r xadd stream:x * f v
        }

        snap_arena_test {SNAP placement: all types placed, no violations} {
            populate_all_types
            assert_equal listpack [r object encoding hash:lp]
            assert_equal listpackex [r object encoding hash:lpex]
            assert_equal hashtable [r object encoding hash:ht]
            assert_equal intset [r object encoding set:intset]
            assert_equal listpack [r object encoding set:lp]
            assert_equal hashtable [r object encoding set:ht]
            assert_equal listpack [r object encoding zset:lp]
            assert {[r object encoding zset:sl] in {skiplist btree}}
            assert_equal listpack [r object encoding list:lp]
            assert_equal quicklist [r object encoding list:ql]
            set st [snap_placement]
            assert_equal 1 [dict get $st arena_available]
            assert_equal [r dbsize] [dict get $st keys]
            assert_equal [dict get $st keys] [dict get $st headers_in_arena]
            assert_equal 0 [dict get $st headers_outside]
            assert_equal 0 [dict get $st violations]
            assert_equal 0 [dict get $st drift_nofork_outside]
            assert_equal 0 [dict get $st drift_fork_inside]
            assert_equal 0 [dict get $st dict_tables_outside]
            assert {[dict get $st dict_tables_in_arena] >= 2}
            # NOFORK: str:small str:embstr str:raw str:int hash:lp hash:lpex set:intset set:lp zset:lp list:lp = 10
            assert_equal 10 [dict get $st class_nofork]
            # FORK: str:big hash:ht set:ht zset:sl list:ql stream:x = 6
            assert_equal 6 [dict get $st class_fork]
        }

        snap_arena_test {SNAP placement: encoding conversions keep placement consistent} {
            populate_all_types
            # listpack -> hashtable (hash), intset -> listpack -> hashtable (set), listpack -> skiplist (zset)
            for {set i 0} {$i < 600} {incr i} { r hset hash:lp g$i v }
            assert_equal hashtable [r object encoding hash:lp]
            r sadd set:intset notanint
            assert_equal listpack [r object encoding set:intset]
            for {set i 0} {$i < 600} {incr i} { r sadd set:intset s$i }
            assert_equal hashtable [r object encoding set:intset]
            for {set i 0} {$i < 300} {incr i} { r zadd zset:lp $i n$i }
            assert {[r object encoding zset:lp] in {skiplist btree}}
            # quicklist -> listpack (list shrink) and listpack -> quicklist (list grow)
            for {set i 0} {$i < 1998} {incr i} { r lpop list:ql }
            assert_equal listpack [r object encoding list:ql]
            for {set i 0} {$i < 2000} {incr i} { r rpush list:lp [string repeat y 100] }
            assert_equal quicklist [r object encoding list:lp]
            set st [snap_placement]
            assert_equal 0 [dict get $st violations]
            assert_equal 0 [dict get $st headers_outside]
            assert_equal 0 [dict get $st drift_nofork_outside]
            assert_equal 0 [dict get $st drift_fork_inside]
            # NOFORK now: str:small str:embstr str:raw str:int hash:lpex set:lp list:ql = 7
            assert_equal 7 [dict get $st class_nofork]
        }

        snap_arena_test {SNAP placement: string growth past the threshold relocates the value} {
            r flushall
            r set k [string repeat a 100]
            assert_equal 1 [dict get [snap_placement] class_nofork]
            r append k [string repeat b 5000]
            set st [snap_placement]
            assert_equal 1 [dict get $st class_fork]
            assert_equal 0 [dict get $st drift_fork_inside]
            assert_equal 0 [dict get $st violations]
            assert_equal [string repeat a 100][string repeat b 5000] [r get k]
            r set k2 [string repeat a 100]
            r setrange k2 6000 z
            r set k3 [string repeat a 100]
            r setbit k3 50000 1
            set st [snap_placement]
            assert_equal 3 [dict get $st class_fork]
            assert_equal 0 [dict get $st drift_fork_inside]
            assert_equal 0 [dict get $st violations]
        }

        snap_arena_test {SNAP placement: DEBUG RELOAD, DUMP/RESTORE and RENAME re-place values} {
            populate_all_types
            set before [snap_placement]
            r debug reload
            set after [snap_placement]
            assert_equal [dict get $before class_nofork] [dict get $after class_nofork]
            assert_equal [dict get $before class_fork] [dict get $after class_fork]
            assert_equal 0 [dict get $after violations]
            assert_equal 0 [dict get $after drift_nofork_outside]
            set dump [r dump hash:lp]
            r restore hash:lp:restored 0 $dump
            r rename str:raw str:raw:renamed
            r copy set:intset set:intset:copy
            set st [snap_placement]
            assert_equal 0 [dict get $st violations]
            assert_equal 0 [dict get $st drift_nofork_outside]
            assert_equal 12 [dict get $st class_nofork]
        }

        snap_arena_test {SNAP placement: OBJECT ENCODING, MEMORY USAGE, DEBUG OBJECT unaffected} {
            populate_all_types
            assert_equal embstr [r object encoding str:embstr]
            assert_equal raw [r object encoding str:raw]
            assert_equal int [r object encoding str:int]
            assert {[r memory usage str:raw] > 200}
            assert_match {*encoding:raw*} [r debug object str:raw]
            assert_match {*encoding:listpack*} [r debug object hash:lp]
        }

        proc wait_hybrid_snapshot_done {} {
            wait_for_condition 300 100 {
                [s rdb_bgsave_in_progress] == 0 && [s hybrid_snapshot_save_in_progress] == 0
            } else { fail "hybrid snapshot did not finish" }
        }

        proc populate_fillers {n} {
            for {set i 0} {$i < $n} {incr i} { r set filler:$i [string repeat f 60] }
        }

        test {Hybrid snapshot: static dataset saves and reloads identically} {
            populate_all_types
            populate_fillers 500
            set digest [debug_digest]
            r bgsave
            wait_hybrid_snapshot_done
            assert_equal ok [s rdb_last_bgsave_status]
            assert_equal 0 [s rdb_changes_since_last_save]
            r debug reload nosave
            assert_equal $digest [debug_digest]
            snap_assert_placement_clean
        }

        test {Hybrid snapshot: INFO exposes progress while the save runs, CONFIG SET rdb-key-save-delay reaches the scan thread} {
            populate_fillers 3000
            r config set rdb-key-save-delay 100000   ;# 100 ms per key: 3000 keys would take 5 minutes
            r bgsave
            wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            assert {[s hybrid_snapshot_save_dicts_total] >= 1}
            set t0 [clock milliseconds]
            r config set rdb-key-save-delay 0
            wait_hybrid_snapshot_done
            assert {[clock milliseconds] - $t0 < 5000}
            assert_equal ok [s rdb_last_bgsave_status]
            assert {[s hybrid_snapshot_save_in_progress] == 0}
        }

        proc snap_main_table_size {} {
            regexp {main hash table\):\n table size: (\d+)} [r debug htstats 9] -> size
            return $size
        }

        # Table 0 and, while rehashing, table 1 of db 9's keyspace dict: {size keys ?size keys?}
        proc snap_main_tables {} {
            set ht [lindex [split [r debug htstats 9] {[}] 1]   ;# the [Dictionary HT] section
            set l {}
            foreach {-> size keys} [regexp -all -inline {table size: (\d+)\n number of elements: (\d+)} $ht] { lappend l $size $keys }
            return $l
        }

        # Fill db 9 to just under 1:1, start a slow save and wait for the scan
        # thread to be on the dict (past its layout); returns the table size.
        proc snap_start_held_save {nkeys delay} {
            r flushall
            populate_fillers $nkeys
            wait_for_condition 100 20 {![string match "*rehashing target*" [r debug htstats 9]]} else { fail "rehash did not finish" }
            set size0 [snap_main_table_size]
            r config set rdb-key-save-delay $delay
            r bgsave
            wait_for_condition 50 50 {[s rdb_bgsave_in_progress] == 1} else { fail "save not started" }
            if {[s hybrid_snapshot_save_in_progress]} {
                # the layout is held once the thread is on the dict: wait for its
                # first dispatched key, which a slow start (sanitizer builds) can
                # otherwise delay past the adds
                wait_for_condition 100 50 {[s hybrid_snapshot_save_keys_nofork] + [s hybrid_snapshot_save_keys_fork] >= 1} else { fail "scan thread did not reach the dict" }
            }
            return $size0
        }

        snap_arena_test {Hybrid snapshot: a held keyspace dict keeps table 0 during a save and grows into a table 1 at 1:1, rehashing afterwards} {
            # a small window: nearly every write meets a bucket ahead of it
            r debug hybrid-snapshot window-buckets 16
            set size0 [snap_start_held_save 2000 3000]   ;# 2000 keys x 3 ms: about 6 s
            assert_equal 2048 $size0
            # far more adds than an expand needs, but short of the 4:1 that
            # DICT_RESIZE_AVOID waits for (8000 < 4 x 2048): the tables are in
            # the DONTFORK arena, so the dict grows as with no child, into a
            # new table 1 while the thread keeps reading table 0
            for {set i 0} {$i < 6000} {incr i} { r set grow:$i x }
            lassign [snap_main_tables] s0 k0 s1 k1
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            assert_equal $size0 $s0
            assert {$s1 ne "" && $s1 > $size0}
            assert {$k1 >= 1000}   ;# the adds after the expand went to table 1
            assert_equal 8000 [r dbsize]
            r config set rdb-key-save-delay 0
            wait_hybrid_snapshot_done
            assert_equal ok [s rdb_last_bgsave_status]
            # released: the rehash runs to the end
            wait_for_condition 100 50 {![string match "*rehashing target*" [r debug htstats 9]] && [snap_main_table_size] > $size0} else {
                fail "table did not finish resizing after the save"
            }
            assert_equal 8000 [r dbsize]
            r debug hybrid-snapshot window-buckets 2048
            r flushall
        }

        # The live keyspace has each grow:$i once, with value $val.
        proc snap_assert_grow_keys {n val} {
            for {set i 0} {$i < $n} {incr i 500} {
                set names {}
                for {set j $i} {$j < $i + 500 && $j < $n} {incr j} { lappend names grow:$j }
                foreach v [r mget {*}$names] { assert_equal $val $v }
            }
            set keys [r keys *]
            assert_equal [llength $keys] [llength [lsort -unique $keys]]
            assert_equal [llength $keys] [r dbsize]
        }

        snap_arena_test {Hybrid snapshot: a held dict that grows a table 1 under adds, updates, deletes and renames saves the fork instant and keeps the live keyspace exact} {
            r debug hybrid-snapshot window-buckets 16
            r flushall
            # 2048 buckets: about 950 adds before 1:1
            populate_fillers 1100
            wait_for_condition 100 20 {![string match "*rehashing target*" [r debug htstats 9]]} else { fail "rehash did not finish" }
            assert_equal 2048 [snap_main_table_size]
            set ref [debug_digest]
            r config set rdb-key-save-delay 4000   ;# 1100 keys x 4 ms: about 4.4 s
            r bgsave
            wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            wait_for_condition 100 50 {[s hybrid_snapshot_save_keys_nofork] + [s hybrid_snapshot_save_keys_fork] >= 1} else { fail "scan thread did not reach the dict" }
            set rd [redis_deferring_client]
            $rd select 9
            set n 1
            for {set i 0} {$i < 6000} {incr i} {
                $rd set grow:$i x; incr n
                if {$i % 10 == 0} {
                    set f [expr {($i / 10) % 1100}]
                    switch [expr {($i / 10) % 4}] {
                        0 { $rd append filler:$f y }
                        1 { $rd del filler:$f }
                        2 { $rd rename filler:$f renamed:$f }
                        3 { $rd set filler:$f back }
                    }
                    incr n
                }
            }
            # after the expand: every added key again, and keys of table 0 the
            # thread has not read
            for {set i 0} {$i < 6000} {incr i} { $rd append grow:$i y; incr n }
            for {set f 1} {$f < 1100} {incr f 7} { $rd append filler:$f z; incr n }
            for {set i 0} {$i < $n} {incr i} { catch {$rd read} }
            $rd close
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            assert_match {*rehashing target*} [r debug htstats 9]
            snap_assert_grow_keys 6000 xy
            r config set rdb-key-save-delay 0
            wait_hybrid_snapshot_done
            assert_equal ok [s rdb_last_bgsave_status]
            snap_assert_grow_keys 6000 xy   ;# after the save
            r debug reload nosave
            assert_equal $ref [debug_digest]
            r debug hybrid-snapshot window-buckets 2048
            r flushall
        }

        test {Classic save: DICT_RESIZE_AVOID still holds while a fork child maps the tables} {
            # Off holds until restart: the test has a server of its own.
            start_server {overrides {hybrid-snapshot yes save ""}} {
                r config set hybrid-snapshot no
                set size0 [snap_start_held_save 2000 3000]   ;# a classic child: 2000 keys x 3 ms
                assert_equal 0 [s hybrid_snapshot_save_in_progress]
                for {set i 0} {$i < 6000} {incr i} { r set grow:$i x }
                assert_equal 1 [s rdb_bgsave_in_progress]
                # 8000 keys in 2048 buckets is short of 4:1: no expand with a child
                assert_equal [list $size0 8000] [snap_main_tables]
                wait_for_condition 100 100 {[s rdb_bgsave_in_progress] == 0} else { fail "classic save did not finish" }
                assert_equal ok [s rdb_last_bgsave_status]
            }
        }

        test {Hybrid snapshot: writes during the save are applied in place, snapshot keeps the fork instant} {
            populate_all_types
            populate_fillers 3000
            set digest [debug_digest]
            # slow enough that the writes below always race the scan, even on a
            # loaded CI box (the delay is reset to 0 once they are done)
            r config set rdb-key-save-delay 5000
            r bgsave
            wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            # mutate keys pending save of every kind while the scan runs
            r set str:small changed
            r del str:raw
            r set brand:new 1
            r append str:embstr [string repeat z 6000]
            r hset hash:lp f3 v3
            r hset hash:lpex f9 v9
            r expire set:intset 1000
            r incr str:int
            r rpush list:lp d
            r rename zset:lp zset:renamed
            r setrange str:big 0 XYZ
            r sadd set:ht extra
            r zadd zset:sl 999 extra
            r xadd stream:x * g w
            r del filler:1
            r set filler:1 back
            r del filler:2
            # header-only changes of HYBSNAP_FORK keys (the TTL)
            r expire hash:ht 1000
            r expire list:ql 1000
            r persist list:ql
            # encoding conversions of HYBSNAP_NOFORK keys pending save
            for {set i 0} {$i < 600} {incr i} { r hset hash:lp c$i v }
            assert_equal hashtable [r object encoding hash:lp]
            r sadd set:intset notanint
            for {set i 0} {$i < 600} {incr i} { r sadd set:intset s$i }
            assert_equal hashtable [r object encoding set:intset]
            for {set i 0} {$i < 300} {incr i} { r zadd zset:renamed $i n$i }
            assert {[r object encoding zset:renamed] in {skiplist btree}}
            for {set i 0} {$i < 2000} {incr i} { r rpush list:lp [string repeat y 100] }
            assert_equal quicklist [r object encoding list:lp]
            for {set i 0} {$i < 1998} {incr i} { r lpop list:ql }
            assert_equal listpack [r object encoding list:ql]
            # the live keyspace reflects the writes immediately
            assert_equal changed [r get str:small]
            assert_equal 0 [r exists str:raw]
            assert_equal 1 [r exists brand:new]
            assert_equal v3 [r hget hash:lp f3]
            assert_equal back [r get filler:1]
            assert_equal 0 [r exists filler:2]
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            r config set rdb-key-save-delay 0
            wait_hybrid_snapshot_done
            assert_equal ok [s rdb_last_bgsave_status]
            # after the merge the live keyspace is unchanged
            assert_equal changed [r get str:small]
            assert_equal 0 [r exists str:raw]
            assert_equal 12346 [r get str:int]
            assert_equal v3 [r hget hash:lp f3]
            assert_equal v9 [r hget hash:lpex f9]
            assert {[r ttl set:intset] > 0}
            assert_equal 1 [r exists zset:renamed]
            assert_equal 0 [r exists zset:lp]
            assert_equal XYZ [string range [r get str:big] 0 2]
            assert_equal 1 [r sismember set:ht extra]
            assert_equal 999 [r zscore zset:sl extra]
            assert_equal 2 [r llen list:ql]
            assert_equal 2004 [r llen list:lp]
            assert_equal 603 [r hlen hash:lp]
            assert_equal 606 [r scard set:intset]
            assert_equal 302 [r zcard zset:renamed]
            assert_equal back [r get filler:1]
            assert_equal 0 [r exists filler:2]
            assert {[r ttl hash:ht] > 0}
            assert_equal -1 [r ttl list:ql]
            assert_equal 600 [r hlen hash:ht]
            snap_assert_placement_clean
            # the file holds exactly the fork-instant keyspace
            r debug reload nosave
            assert_equal $digest [debug_digest]
            assert_equal hello [r get str:small]
            assert_equal 1 [r exists str:raw]
            assert_equal 0 [r exists brand:new]
            assert_equal 1 [r exists filler:2]
        }

        foreach policy {allkeys-lru allkeys-lfu} {
            test "Hybrid snapshot: reads and writes during the save under $policy" {
                r config set maxmemory-policy $policy
                populate_all_types
                populate_fillers 3000
                set digest [debug_digest]
                r config set rdb-key-save-delay 300
                r bgsave
                wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
                for {set i 0} {$i < 500} {incr i} { r get filler:$i; r hget hash:lp f1; r lindex list:ql 0 }
                r set str:small changed
                r incr str:int
                r config set rdb-key-save-delay 0
                wait_hybrid_snapshot_done
                assert_equal ok [s rdb_last_bgsave_status]
                assert_equal changed [r get str:small]
                r debug reload nosave
                assert_equal $digest [debug_digest]
                r config set maxmemory-policy noeviction
            }
        }

        test {Hybrid snapshot: active defrag enabled during a save} {
            populate_all_types
            populate_fillers 3000
            set digest [debug_digest]
            r config set active-defrag-ignore-bytes 1
            r config set active-defrag-threshold-lower 0
            r config set active-defrag-cycle-min 50
            if {[catch {r config set activedefrag yes} e]} {
                # defrag not supported on this allocator build
                r config set activedefrag no
            }
            r config set rdb-key-save-delay 300
            r bgsave
            wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            for {set i 0} {$i < 1000} {incr i} { r set filler:$i [string repeat g 70] }
            for {set i 1000} {$i < 1500} {incr i} { r del filler:$i }
            after 300
            r config set rdb-key-save-delay 0
            wait_hybrid_snapshot_done
            assert_equal ok [s rdb_last_bgsave_status]
            r config set activedefrag no
            snap_assert_placement_clean
            r debug reload nosave
            assert_equal $digest [debug_digest]
        }

        test {Hybrid snapshot: FLUSHALL during the save aborts it and the next save works} {
            populate_all_types
            populate_fillers 3000
            r config set rdb-key-save-delay 300
            r bgsave
            wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            r flushall
            assert_equal 0 [r dbsize]
            assert_equal 0 [s hybrid_snapshot_save_in_progress]
            wait_hybrid_snapshot_done
            r config set rdb-key-save-delay 0
            r set after 1
            r bgsave
            wait_hybrid_snapshot_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal 1 [r get after]
            assert_equal 1 [r dbsize]
        }

        test {Hybrid snapshot: DEBUG RELOAD during the save hands the dbs to it; the save completes with the fork instant} {
            populate_all_types
            populate_fillers 3000
            r set marker before
            r save                              ;# dump A: the state DEBUG RELOAD will bring back
            set digest_a [debug_digest]
            r set marker fork-instant
            r set extra 1
            set digest_b [debug_digest]         ;# the fork instant
            r config set rdb-key-save-delay 300
            r bgsave
            wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            r debug reload nosave               ;# empties every db (handed to the save) and loads dump A
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            assert_equal $digest_a [debug_digest]
            r config set rdb-key-save-delay 0
            wait_hybrid_snapshot_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave               ;# the dump the save wrote
            assert_equal $digest_b [debug_digest]
            snap_assert_placement_clean
        }

        test {Hybrid snapshot: DEBUG LOADAOF during the save hands the dbs to it; the save completes with the fork instant} {
            populate_all_types
            populate_fillers 3000
            r config set appendonly yes          ;# the rewrite's base holds the data; no FLUSHALL in the AOF (a replayed
            waitForBgrewriteaof r                ;# FLUSHALL kills the RDB child, in the classic save as here)
            set digest [debug_digest]
            r config set rdb-key-save-delay 300
            r bgsave
            wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            r debug loadaof                     ;# empties every db (handed to the save) and replays the AOF
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            assert_equal $digest [debug_digest]
            r config set rdb-key-save-delay 0
            wait_hybrid_snapshot_done
            assert_equal ok [s rdb_last_bgsave_status]
            r config set appendonly no
            r debug reload nosave               ;# the dump the save wrote
            assert_equal $digest [debug_digest]
            snap_assert_placement_clean
        }

        test {Hybrid snapshot: FLUSHDB during the save empties the live db at once and the save completes with the fork-instant keys} {
            foreach async {{} async} {
                r flushall
                populate_fillers 3000
                set digest [debug_digest]
                r config set rdb-key-save-delay 300
                r bgsave
                wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
                set mem_full [s used_memory]
                r flushdb {*}$async
                # the live db is empty for everyone right away; the save goes on
                # over the detached fork-instant keyspace
                assert_equal 0 [r dbsize]
                assert_equal 1 [s hybrid_snapshot_save_in_progress]
                r set after:flush 1
                assert_equal 1 [r dbsize]
                r config set rdb-key-save-delay 0
                wait_hybrid_snapshot_done
                assert_equal ok [s rdb_last_bgsave_status]
                # the detached keyspace is freed (on BIO) once the save is done with it
                wait_for_condition 100 50 {[s lazyfree_pending_objects] == 0 && [s used_memory] < $mem_full - 100000} else {
                    fail "flushed keyspace not released after the save"
                }
                r debug reload nosave
                assert_equal $digest [debug_digest]
                assert_equal 3000 [r dbsize]
                assert_equal 0 [r exists after:flush]
            }
        }

        test {Hybrid snapshot: SWAPDB during the save keeps the save running, keys stay under their fork-instant db} {
            r flushall
            populate_fillers 3000
            r select 10
            populate 100 ten: 40
            r select 9
            set digest [debug_digest]
            r config set rdb-key-save-delay 300
            r bgsave
            wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            r swapdb 9 10
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            assert_equal 100 [r dbsize]            ;# db 9 now holds the former db 10
            r set swapped:probe 1                  ;# a write through the swapped db reaches the right kvstore
            r select 10
            assert_equal 3000 [r dbsize]
            r set filler:0 [string repeat s 60]    ;# in-place write on a key pending save of the swapped store
            r select 9
            r config set rdb-key-save-delay 0
            wait_hybrid_snapshot_done
            assert_equal ok [s rdb_last_bgsave_status]
            # the dump holds the fork instant: 3000 fillers in db 9, 100 keys in db 10
            r debug reload nosave
            assert_equal $digest [debug_digest]
            assert_equal 3000 [r dbsize]
            r select 10
            assert_equal 100 [r dbsize]
            r select 9
            r flushall
        }

        test {Hybrid snapshot: disk-based full sync places values on the replica and matches the master} {
            populate_all_types
            set digest [debug_digest]
            start_server {overrides {hybrid-snapshot yes}} {
                r replicaof [srv -1 host] [srv -1 port]
                wait_for_condition 100 100 {
                    [s master_link_status] eq {up}
                } else { fail "replication not established" }
                wait_for_condition 50 100 {
                    [r dbsize] == [[srv -1 client] dbsize]
                } else { fail "replica did not receive all keys" }
                assert_equal $digest [debug_digest]
                if {[snap_arena_available]} {
                    set st [snap_placement]
                    assert_equal 0 [dict get $st violations]
                    assert_equal 0 [dict get $st headers_outside]
                    assert_equal 10 [dict get $st class_nofork]
                    assert_equal 6 [dict get $st class_fork]
                }
            }
        }
    }
}

# ---------------------------------------------------------------------------
# Verification harness (spec 7.1 / 9 M1 deliverables): randomized writers over
# every keyspace write path while a hybrid save runs, then reload-and-diff
# against the fork-instant reference (DEBUG DIGEST taken right before BGSAVE),
# static equivalence against a classic save, CoW comparison, child crash and
# shutdown during a save, and a cluster-mode (per-slot) run.
# ---------------------------------------------------------------------------

set ::snap_module [file normalize tests/modules/datatype.so]

proc snap_hybrid_supported {} { return 1 }

proc snap_wait_save_started {} {
    wait_for_condition 100 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
}

proc snap_wait_bgsave_done {} {
    wait_for_condition 300 100 {
        [s rdb_bgsave_in_progress] == 0 && [s hybrid_snapshot_save_in_progress] == 0
    } else { fail "bgsave did not finish" }
}

# The address of a key's kvobj, from DEBUG OBJECT.
proc snap_addr_of {key} {
    if {![regexp {at:(0x[0-9a-fA-F]+)} [r debug object $key] -> a]} { fail "no address in DEBUG OBJECT $key" }
    return $a
}

proc snap_seq_list {prefix n} {
    set l {}
    for {set k 0} {$k < $n} {incr k} { lappend l $prefix$k }
    return $l
}
proc snap_seq_pairs {prefix n} {
    set l {}
    for {set k 0} {$k < $n} {incr k} { lappend l $prefix$k v$k }
    return $l
}
proc snap_zpairs {n} {
    set l {}
    for {set k 0} {$k < $n} {incr k} { lappend l $k m$k }
    return $l
}

# Bulk payloads that push a small encoding past its conversion threshold
# (hash/set/zset listpack limit 128 entries, list listpack limit 8 KB).
set ::snap_bulk_hash [snap_seq_pairs g 140]
set ::snap_bulk_set [snap_seq_list q 140]
set ::snap_bulk_zset [snap_zpairs 140]
set ::snap_bulk_list [lrepeat 100 [string repeat y 100]]

# type + DEBUG DIGEST-VALUE of every key of the selected db (pipelined), for a
# readable diff when the whole-keyspace digest differs.
# The base file named by the multi-part AOF manifest (type b), full path.
proc snap_aof_base_file {} {
    set dir [file join [lindex [r config get dir] 1] [lindex [r config get appenddirname] 1]]
    set fh [open [file join $dir "[lindex [r config get appendfilename] 1].manifest"] r]
    set manifest [read $fh]
    close $fh
    foreach line [split $manifest "\n"] {
        if {[regexp {^file (\S+) seq \d+ type b} $line -> name]} { return [file join $dir $name] }
    }
    error "no base file in the AOF manifest: $manifest"
}

# The db arguments of the SELECT commands of a command-form AOF file, in order.
proc snap_aof_select_sequence {path} {
    set fh [open $path r]
    fconfigure $fh -translation binary
    set data [read $fh]
    close $fh
    set lines [split $data "\r\n"]
    set out {}
    for {set i 0} {$i < [llength $lines]} {incr i} {
        if {[lindex $lines $i] eq "SELECT" && [string match {$*} [lindex $lines [expr {$i - 2}]]]} {
            lappend out [lindex $lines [expr {$i + 4}]]
        }
    }
    return $out
}

proc snap_key_digests {{level 0}} {
    set keys [lsort [[srv $level client] keys *]]
    set rd [redis_deferring_client $level]
    foreach k $keys { $rd type $k; $rd debug digest-value $k; $rd pttl $k }
    set d [dict create]
    foreach k $keys {
        set t [$rd read]; set dg [$rd read]; set ttl [$rd read]
        dict set d $k [list $t $dg [expr {$ttl >= 0 ? "ttl" : "nottl"}]]
    }
    $rd close
    dict set d "#dbsize" [list [[srv $level client] dbsize] [llength $keys] -]
    return $d
}

proc snap_fail_with_diff {ref got what} {
    set diff {}
    foreach k [dict keys $ref] {
        if {![dict exists $got $k]} { lappend diff "$k: missing ([lindex [dict get $ref $k] 0])"; continue }
        if {[dict get $got $k] ne [dict get $ref $k]} { lappend diff "$k: [dict get $ref $k] -> [dict get $got $k]" }
    }
    foreach k [dict keys $got] { if {![dict exists $ref $k]} { lappend diff "$k: extra ([lindex [dict get $got $k] 0])" } }
    fail "$what: [llength $diff] keys differ: [join [lrange $diff 0 9] {; }]"
}

proc snap_rdb_path {} {
    return [file join [lindex [r config get dir] 1] [lindex [r config get dbfilename] 1]]
}

# Base dataset for the harness: every type in both classes, key TTLs and hash
# field TTLs that outlive the test, optionally module keys and two more dbs.
# Deterministic (explicit stream IDs) so two servers produce the same digest.
proc snap_populate_race {multidb module} {
    r flushall
    set big [string repeat B 9000]
    for {set i 0} {$i < 80} {incr i} {
        r set s:$i v$i
        r set n:$i $i
        r hset h:$i f0 a f1 b f2 c
        r sadd st:$i 1 2 3
        r zadd z:$i 1 a 2 b 3 c
        r rpush l:$i a b c
        if {$i % 3 == 0} { r expire s:$i 100000 }
        if {$i % 2 == 0} { r hexpire h:$i 100000 fields 1 f0 }
        if {$i < 20} {
            r set b:$i $big
            r pexpire b:$i 100000000
            r xadd x:$i [expr {$i + 1}]-1 f v
            r xadd x:$i [expr {$i + 1}]-2 f w
            if {$module} { r datatype.set m:$i $i str$i }
        }
        if {$i < 10} {
            r hset hbig:$i {*}[snap_seq_pairs f 600]
            r hexpire hbig:$i 100000 fields 1 f1
            r rpush lbig:$i {*}[lrepeat 2000 [string repeat y 100]]
            r sadd stbig:$i {*}[snap_seq_list m 600]
            r zadd zbig:$i {*}[snap_zpairs 300]
        }
    }
    for {set i 0} {$i < 3000} {incr i} { r set filler:$i [string repeat f 60] }
    if {$multidb} {
        r select 1
        for {set i 0} {$i < 200} {incr i} { r set d1:$i v$i; r hset d1h:$i f v }
        r set d1:big $big
        r select 2
        r rpush d2:l {*}[lrepeat 2000 z]
        r select 9
    }
}

# One random write over the keyspace built by snap_populate_race, drawn from
# the write-path audit: value writes of both classes, class-crossing growth and
# encoding conversions, header-only mutations of HYBSNAP_FORK keys (EXPIRE/PERSIST
# on b:*, hbig:*), deletes, re-adds, RENAME/COPY/MOVE/RESTORE, hash field TTLs,
# streams, module writes, short-lived keys (lazy and active expiry) and reads.
# Returns 1 if the command was accepted; error replies (WRONGTYPE, missing
# source, CROSSSLOT in cluster mode, OOM under eviction) are expected and
# return 0.
proc snap_random_op {multidb module} {
    set i [randomInt 80]
    set j [randomInt 80]
    set k [randomInt 10]
    switch [randomInt 44] {
        0 { set cmd [list set s:$i v[randomInt 1000]] }
        1 { set cmd [list set s:$i [string repeat B 9000]] }
        2 { set cmd [list append s:$i [string repeat a 5000]] }
        3 { set cmd [list setrange s:$i 100 xyz] }
        4 { set cmd [list incr n:$i] }
        5 { set cmd [list getex s:$i ex 1000] }
        6 { set cmd [list getdel s:$i] }
        7 { set cmd [list del s:$i h:$i] }
        8 { set cmd [list unlink l:$i z:$i] }
        9 { set cmd [list expire s:$i 1000] }
        10 { set cmd [list pexpire b:[randomInt 20] 1000000] }
        11 { set cmd [list persist b:[randomInt 20]] }
        12 { set cmd [list rename s:$i s:$j] }
        13 { set cmd [list copy s:$i s:$j replace] }
        14 {
            if {[catch {set dump [r dump s:$i]}] || $dump eq ""} { return 0 }
            set cmd [list restore s:$j 0 $dump replace]
        }
        15 { if {!$multidb} { return 1 }; set cmd [list move s:$i 1] }
        16 { set cmd [list hset h:$i f[randomInt 20] v[randomInt 100]] }
        17 { set cmd [list hset h:$i {*}$::snap_bulk_hash] }
        18 { set cmd [list hdel h:$i f1 f2] }
        19 { set cmd [list hexpire h:$i 1000 fields 1 f0] }
        20 { set cmd [list hpersist h:$i fields 1 f0] }
        21 { set cmd [list hincrby h:$i cnt 1] }
        22 { set cmd [list sadd st:$i [randomInt 100]] }
        23 { set cmd [list sadd st:$i m[randomInt 100]] }
        24 { set cmd [list sadd st:$i {*}$::snap_bulk_set] }
        25 { set cmd [list srem st:$i 1 m1] }
        26 { set cmd [list spop st:$i] }
        27 { set cmd [list zadd z:$i [randomInt 100] m[randomInt 50]] }
        28 { set cmd [list zadd z:$i {*}$::snap_bulk_zset] }
        29 { set cmd [list zpopmin z:$i] }
        30 { set cmd [list rpush l:$i x] }
        31 { set cmd [list rpush l:$i {*}$::snap_bulk_list] }
        32 { set cmd [list ltrim l:$i 0 1] }
        33 { set cmd [list lpop l:$i] }
        34 { set cmd [list lset l:$i 0 first] }
        35 { set cmd [list xadd x:[randomInt 20] * f v] }
        36 { set cmd [list xtrim x:[randomInt 20] maxlen 1] }
        37 { if {!$module} { return 1 }; set cmd [list datatype.set m:[randomInt 20] [randomInt 100] s[randomInt 9]] }
        38 { set cmd [list set exp:$i v px [expr {50 + [randomInt 400]}]] }
        39 { set cmd [list get exp:$i] }
        40 { set cmd [list hset hbig:$k f[randomInt 700] w] }
        41 { set cmd [list rpush lbig:$k tail] }
        42 { set cmd [list hexpire hbig:$k 1000 fields 1 f2] }
        43 { set cmd [list ltrim lbig:$k 0 1] }
    }
    set ::snap_last_op [lrange $cmd 0 1]
    if {[catch {r {*}$cmd} err]} {
        if {$::verbose && ![string match {*WRONGTYPE*} $err] && ![string match {*no such key*} $err]
            && ![string match {*CROSSSLOT*} $err] && ![string match {*OOM*} $err]} {
            puts "snap_random_op: [lrange $cmd 0 1] -> $err"
        }
        return 0
    }
    return 1
}

# One race iteration: reference digest, slow hybrid save, 'ops' random writes
# (optionally under an eviction policy with maxmemory tight enough to evict
# during the save), reload the produced file and compare with the reference.
proc snap_race_iteration {ops multidb module {policy ""}} {
    r config set maxmemory 0
    r config set maxmemory-policy noeviction
    snap_populate_race $multidb $module
    set ref [debug_digest]
    set refkeys [snap_key_digests]
    r config set rdb-key-save-delay 400
    r bgsave
    snap_wait_save_started
    set evicted0 [s evicted_keys]
    if {$policy ne ""} {
        r config set maxmemory-policy $policy
        # already over: the next writes evict (what the save itself holds is not counted)
        r config set maxmemory [expr {[s used_memory] - [s mem_not_counted_for_evict] - 4096}]
    }
    set okops 0
    r config set slowlog-log-slower-than 1000
    r slowlog reset
    r config set latency-monitor-threshold 2
    r latency reset
    set t0 [clock milliseconds]
    set raced 0
    set racing 1
    for {set n 0} {$n < $ops} {incr n} {
        incr okops [snap_random_op $multidb $module]
        if {$racing} { incr raced }
        if {$n % 50 == 49 && $racing} { set racing [s hybrid_snapshot_save_in_progress] }
    }
    set t1 [clock milliseconds]
    if {$::verbose} {
        foreach e [r slowlog get 8] { puts "  slow: [lindex $e 2] us [lrange [lindex $e 3] 0 2]" }
        puts "  latency latest: [r latency latest]"
        puts "snap_race_iteration: $ops ops in [expr {$t1 - $t0}] ms, $raced raced the save"
    }
    r config set latency-monitor-threshold 0
    r config set slowlog-log-slower-than 10000
    # most of the writes must have raced the scan
    assert {$raced >= $ops / 2}
    r config set maxmemory 0
    r config set rdb-key-save-delay 0
    snap_wait_bgsave_done
    assert_equal ok [s rdb_last_bgsave_status]
    if {$policy ne ""} {
        set evicted [expr {[s evicted_keys] - $evicted0}]
        if {$::verbose} { puts "snap_race_iteration: $policy evicted $evicted keys, $okops/$ops ops accepted" }
        assert {$evicted > 0}
    } else {
        assert {$okops > $ops / 2}
    }
    snap_assert_placement_clean
    after 500   ;# short-PX keys written during the save must be gone before the reload
    r debug reload nosave
    if {[debug_digest] ne $ref} { snap_fail_with_diff $refkeys [snap_key_digests] "snapshot differs from the fork instant" }
    r config set maxmemory-policy noeviction
}

# Populate 'nkeys' strings of 'valsize' bytes, start a slow save, then either
# overwrite every value or EXPIRE every key while it runs. Returns the child's
# reported CoW bytes (works for both the hybrid and the classic save).
proc snap_cow_run {nkeys valsize delay writer} {
    r flushall
    set rd [redis_deferring_client]
    for {set i 0} {$i < $nkeys} {incr i} { $rd set cow:$i [string repeat v $valsize] }
    for {set i 0} {$i < $nkeys} {incr i} { $rd read }
    r config set rdb-key-save-delay $delay
    r bgsave
    wait_for_condition 100 50 {[s rdb_bgsave_in_progress] == 1} else { fail "bgsave not started" }
    if {$writer ne "none"} {
        for {set i 0} {$i < $nkeys} {incr i} {
            if {$writer eq "set"} {
                $rd set cow:$i [string repeat w $valsize]
            } else {
                $rd expire cow:$i 100000
            }
        }
        for {set i 0} {$i < $nkeys} {incr i} { $rd read }
        # (no "still in progress" check: with serialize-before-write every
        # overwritten bucket is emitted by the main thread and skipped by the
        # scan thread, so the save may legitimately finish before the storm)
    }
    r config set rdb-key-save-delay 0
    snap_wait_bgsave_done
    assert_equal ok [s rdb_last_bgsave_status]
    $rd close
    return [s rdb_last_cow_size]
}

# A full arena: its address range is used up (here: DEBUG ... ARENA-LIMIT). The
# request gets forkable memory and placement is off until restart: a save that
# is running finishes as hybrid, later ones use the classic fork child.
start_server {tags {"snapshot placement external:skip"} overrides {hybrid-snapshot yes save "" appendonly no}} {
    snap_arena_test {SNAP arena full during a hybrid save: that save finishes as hybrid, later ones use the classic child} {
        r config set hybrid-snapshot-small-max-bytes 4096
        # Placed while the arena has room: strings, listpack hashes with and without field TTLs, sets, lists.
        r debug populate 20000 in:s 300
        for {set i 0} {$i < 2000} {incr i} {
            r hset in:h:$i f0 a f1 b
            r hset in:hx:$i f0 a f1 b
            r hexpire in:hx:$i 100000 fields 1 f0
            r sadd in:st:$i 1 2 3
            r rpush in:l:$i a b c
        }
        assert_equal 0 [s hybrid_snapshot_arena_full]
        set ref0 [debug_digest]
        set refkeys0 [snap_key_digests]
        set saves [s hybrid_snapshot_saves]
        r config set dbfilename hyb.rdb
        r config set rdb-key-save-delay 500
        r bgsave
        snap_wait_save_started
        r debug hybrid-snapshot arena-limit 1
        # New keys until a request finds the arena full.
        set rd [redis_deferring_client]
        for {set n 0} {$n < 400 && ![s hybrid_snapshot_arena_full]} {incr n} {
            for {set j 0} {$j < 500} {incr j} { $rd set new:$n:$j [string repeat n 1000] }
            for {set j 0} {$j < 500} {incr j} { $rd read }
        }
        $rd close
        assert_equal 1 [s hybrid_snapshot_arena_full]
        assert_equal 1 [s hybrid_snapshot_save_in_progress]
        # Writes racing the scan on fork-instant keys: they grow and convert with no room in the arena.
        set raced 0
        for {set n 0} {$n < 3000} {incr n} {
            set i [expr {$n * 7 % 2000}]
            switch [expr {$n % 8}] {
                0 { r set in:s:$i x }
                1 { r append in:s:[expr {$i + 2000}] [string repeat y 3000] }
                2 { r hset in:h:$i f0 changed f9 new }
                3 { r hexpire in:h:$i 100000 fields 1 f1 }
                4 { r del in:hx:$i }
                5 { r sadd in:st:$i 4 5 six }
                6 { r rpush in:l:$i d }
                7 { r set fresh:$n [string repeat n 200] }
            }
            if {$n % 100 == 99 && [s hybrid_snapshot_save_in_progress]} { set raced $n }
        }
        assert {$raced >= 1000}
        r config set rdb-key-save-delay 0
        snap_wait_bgsave_done
        assert_equal ok [s rdb_last_bgsave_status]
        assert_equal [expr {$saves + 1}] [s hybrid_snapshot_saves]
        wait_for_log_messages 0 {"*hybrid arena is full*"} 0 50 100

        # Values sit in the arena and outside it now.
        set ref1 [debug_digest]
        set refkeys1 [snap_key_digests]
        set loglines [count_log_lines 0]
        r config set dbfilename cls.rdb
        r bgsave
        snap_wait_bgsave_done
        assert_equal ok [s rdb_last_bgsave_status]
        assert_equal [expr {$saves + 1}] [s hybrid_snapshot_saves]
        wait_for_log_messages 0 {"*Hybrid arena made forkable for a*"} $loglines 50 100

        r debug reload nosave
        if {[debug_digest] ne $ref1} { snap_fail_with_diff $refkeys1 [snap_key_digests] "the classic save differs from the dataset" }
        r config set dbfilename hyb.rdb
        r debug reload nosave
        if {[debug_digest] ne $ref0} { snap_fail_with_diff $refkeys0 [snap_key_digests] "the hybrid save differs from the fork instant" }
    }
}

start_server {tags {"snapshot harness external:skip"} overrides {hybrid-snapshot yes save "" repl-diskless-sync no}} {
    if {[snap_hybrid_supported]} {
        r module load $::snap_module

        proc snap_populate_static {} {
            snap_populate_race [expr {!$::singledb}] 1
            r function flush
            r function load {#!lua name=snaplib
                redis.register_function('snapf', function(keys, args) return 1 end)}
        }

        test {Hybrid snapshot harness: mixed multi-db dataset with functions and module keys reloads identically} {
            snap_populate_static
            set ref [debug_digest]
            set funcs [r function list]
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            set ::snap_hybrid_rdb [snap_rdb_path]
            set out [exec [file normalize src/redis-check-rdb] $::snap_hybrid_rdb]
            assert_match {*RDB looks OK*} $out
            r debug reload nosave
            assert_equal $ref [debug_digest]
            assert_equal $funcs [r function list]
            assert {[lindex [r httl h:0 fields 1 f0] 0] > 0}
            assert {[lindex [r httl hbig:0 fields 1 f1] 0] > 0}
            assert {[r pttl b:0] > 0}
            assert_equal "5 str5" [r datatype.get m:5]
            if {!$::singledb} {
                r select 2
                assert_equal 2000 [r llen d2:l]
                r select 9
            }
        }

        test {Hybrid snapshot harness: hybrid RDB loads into a classic server and equals a classic save of the same dataset} {
            set ref [debug_digest]
            start_server {overrides {hybrid-snapshot no save ""}} {
                r module load $::snap_module
                snap_populate_static
                assert_equal $ref [debug_digest]
                r bgsave
                waitForBgsave r
                r debug reload nosave
                assert_equal $ref [debug_digest]
                file copy -force $::snap_hybrid_rdb [snap_rdb_path]
                r debug reload nosave
                assert_equal $ref [debug_digest]
                assert_equal "5 str5" [r datatype.get m:5]
            }
        }

        set iters [expr {$::accurate ? 100 : 3}]
        test "Hybrid snapshot harness: randomized writers over every path race the save ($iters iterations)" {
            for {set it 0} {$it < $iters} {incr it} {
                snap_race_iteration 400 [expr {!$::singledb}] 1
            }
        }

        foreach policy {allkeys-lru allkeys-lfu} {
            test "Hybrid snapshot harness: randomized writers under $policy with eviction during the save" {
                snap_race_iteration 400 [expr {!$::singledb}] 1 $policy
            }
        }

        # One write that cannot fail on the keyspace below (string keys k:*,
        # lists l:*, sets s:*), so a MULTI block or a script never stops early.
        proc snap_stmt_op {n} {
            set i [randomInt $n]
            set j [expr {($i + 1 + [randomInt [expr {$n - 1}]]) % $n}]   ;# COPY onto itself is an error
            set m [randomInt 1000]
            switch [randomInt 10] {
                0 { return [list set k:$i v$m] }
                1 { return [list append k:$i x] }
                2 { return [list del k:$i] }
                3 { return [list set k:$i [string repeat B 9000]] }
                4 { return [list copy k:$i k:$j replace] }
                5 { return [list set k:$i v ex 100000] }
                6 { return [list getdel k:$i] }
                7 { return [list lmove l:[randomInt 1000] l:[randomInt 1000] left right] }
                8 { return [list smove s:[randomInt 1000] s:[randomInt 1000] m[randomInt 5]] }
                9 { return [list rpush l:[randomInt 1000] $m] }
            }
        }

        test {Hybrid snapshot harness: MULTI and script writers race a full-speed save; the window holds still inside them} {
            # A command keeps writing in place through what its lookups handed
            # out ahead of the thread, and a queued argv may hold a kvobj until
            # the EXEC ends, so hi does not move while the section is open.
            # Long EXECs and scripts against a save that is not slowed down
            # make the thread wait at hi inside their sections; every statement
            # beyond it is emitted ahead.
            r flushall
            set n 500000
            r debug populate $n k 20
            for {set i 0} {$i < 1000} {incr i} {
                r rpush l:$i a b c
                r sadd s:$i m0 m1 m2 m3 m4
            }
            set lua {
                for i = 1, #ARGV, 3 do
                    local op, a, b = ARGV[i], ARGV[i + 1], ARGV[i + 2]
                    if op == 'set' then redis.call('SET', a, b)
                    elseif op == 'append' then redis.call('APPEND', a, 'x')
                    elseif op == 'del' then redis.call('DEL', a)
                    elseif op == 'big' then redis.call('SET', a, string.rep('B', 9000))
                    elseif op == 'copy' then redis.call('COPY', a, b, 'REPLACE')
                    elseif op == 'lmove' then redis.call('LMOVE', a, b, 'LEFT', 'RIGHT')
                    else redis.call('SMOVE', a, b, 'm1') end
                end
                return 1
            }
            set rd [redis_deferring_client]
            set raced 0
            for {set round 0} {$round < 3} {incr round} {
                set ref [debug_digest]
                r bgsave
                snap_wait_save_started
                for {set b 0} {$b < 300 && [s hybrid_snapshot_save_in_progress]} {incr b} {
                    if {$b % 2} {
                        set args {}
                        for {set q 0} {$q < 200} {incr q} {
                            set i [randomInt $n]
                            set j [expr {($i + 1 + [randomInt [expr {$n - 1}]]) % $n}]
                            switch [randomInt 7] {
                                0 { lappend args set k:$i v$q }
                                1 { lappend args append k:$i - }
                                2 { lappend args del k:$i - }
                                3 { lappend args big k:$i - }
                                4 { lappend args copy k:$i k:$j }
                                5 { lappend args lmove l:[randomInt 1000] l:[randomInt 1000] }
                                6 { lappend args smove s:[randomInt 1000] s:[randomInt 1000] }
                            }
                        }
                        $rd eval $lua 0 {*}$args
                        assert_equal 1 [$rd read]
                    } else {
                        $rd multi
                        for {set q 0} {$q < 200} {incr q} { $rd {*}[snap_stmt_op $n] }
                        $rd exec
                        for {set q 0} {$q < 201} {incr q} { $rd read }   ;# OK, then QUEUED for each
                        assert_equal 200 [llength [$rd read]]
                    }
                    incr raced
                }
                snap_wait_bgsave_done
                assert_equal ok [s rdb_last_bgsave_status]
                r debug reload nosave
                assert_equal $ref [debug_digest]
            }
            $rd close
            if {$::verbose} { puts "statement writers: $raced blocks raced the saves" }
            assert {$raced >= 3}
        }

        test {Hybrid snapshot: writes to keys the scan already passed are applied in place, the others are emitted first} {
            r flushall
            populate_fillers 3000
            set ref [debug_digest]
            set saves0 [s hybrid_snapshot_saves]
            r config set rdb-key-save-delay 2000
            r bgsave
            snap_wait_save_started
            wait_for_condition 100 50 {[s hybrid_snapshot_save_keys_nofork] > 1500} else { fail "scan did not reach half" }
            for {set i 0} {$i < 3000} {incr i} { r set filler:$i [string repeat h 60] }
            # Under a loaded machine the writes may outlast the scan: the live
            # counter is reset when the save ends, the last-save one keeps it.
            set still_running [s hybrid_snapshot_save_in_progress]
            set inplace [expr {$still_running ? [hybsnap_stat hybrid_snapshot_save_inplace_writes] : [hybsnap_stat hybrid_snapshot_last_save_inplace_writes]}]
            assert {$inplace > 500}
            assert {$inplace < 3000}
            # the scanned half was written in place, the rest was emitted by the main thread first
            if {$still_running} { assert {[hybsnap_stat hybrid_snapshot_save_main_keys] > 0} }
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            assert_equal [expr {$saves0 + 1}] [s hybrid_snapshot_saves]
            assert {[hybsnap_stat hybrid_snapshot_last_save_inplace_writes] >= $inplace}
            assert_equal [string repeat h 60] [r get filler:0]
            r debug reload nosave
            assert_equal $ref [debug_digest]
            snap_assert_placement_clean
        }

        test {Hybrid snapshot: a write inside the window lowers hi to its bucket or waits for the scan thread, and its key is saved once} {
            r flushall
            populate 10000 sd: 40
            wait_for_condition 100 20 {![string match "*rehashing target*" [r debug htstats 9]]} else { fail "rehash did not finish" }
            set size [snap_main_table_size]
            # a window of half the table: about half of the writes below meet
            # a bucket inside it, the rest one ahead of it
            r debug hybrid-snapshot window-buckets [expr {$size / 2}]
            set ref [debug_digest]
            r config set rdb-key-save-delay 1000   ;# 1 ms x 10000 keys: about 10 s
            r bgsave
            snap_wait_save_started
            # write half of the keys by name, each once
            for {set i 0} {$i < 5000} {incr i} { r set sd:$i [string repeat d 40] }
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            # a write inside the window lowers hi to its bucket (a pullback) or
            # waits while the thread reads that one bucket; after a pullback
            # the bucket is ahead, so the main thread emits the key
            set pullbacks [hybsnap_stat hybrid_snapshot_save_window_pullbacks]
            set waits [hybsnap_stat hybrid_snapshot_save_window_waits]
            assert {$pullbacks > 0}
            assert {[hybsnap_stat hybrid_snapshot_save_main_keys] >= $pullbacks}
            assert {[hybsnap_stat hybrid_snapshot_save_window_waits_ahead] <= $waits}
            set hist 0
            foreach b {lt_1us lt_10us lt_100us lt_1ms ge_1ms} { incr hist [hybsnap_stat hybrid_snapshot_save_window_waits_$b] }
            assert_equal $waits $hist
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            assert_equal [string repeat d 40] [r get sd:0]
            # the counters describe the save that just ended until the next one starts
            assert {[hybsnap_stat hybrid_snapshot_save_window_pullbacks] >= $pullbacks}
            r debug reload nosave
            assert_equal $ref [debug_digest]
            r debug hybrid-snapshot window-buckets 2048
            snap_assert_placement_clean
        }

        test {Hybrid snapshot: a long script holds the scan thread at its window; the save goes on when it ends} {
            r flushall
            populate 100000 sl: 10
            r set probe x
            set ref [debug_digest]
            r config set rdb-key-save-delay 20   ;# 20 us x 100k keys: about 2 s of scan
            r bgsave
            snap_wait_save_started
            # One write section for the whole script: the thread reads its
            # window (W buckets) and waits at hi until the script ends.
            set t0 [clock milliseconds]
            # (TIME is frozen inside a script: a fixed number of reads instead)
            r eval {
                for i = 1, 3000000 do redis.call('get', 'probe') end
                return 1
            } 0
            set script_ms [expr {[clock milliseconds] - $t0}]
            set stall_ms [hybsnap_stat hybrid_snapshot_save_scan_stall_ms]
            if {$::verbose} { puts "long script: $script_ms ms, scan stalled $stall_ms ms" }
            assert {$script_ms >= 200}
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            assert {[hybsnap_stat hybrid_snapshot_save_scan_stalls] >= 1}
            assert {$stall_ms <= $script_ms}
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal $ref [debug_digest]
            snap_assert_placement_clean
        }

        test {Hybrid snapshot harness: keys with module metadata leave the arena, survive writes during the save and reload with their metadata} {
            r module load [file normalize tests/modules/test_keymeta.so]
            r debug enable-keymeta-runtime-registration 1
            r keymeta.register SNPM 1 KEEPONCOPY:KEEPONRENAME:ALLOWIGNORE:RDBLOAD:RDBSAVE
            r flushall
            # every small-class encoding: raw and embedded strings, listpack
            # hash, listpack-ex hash (field TTL), intset
            r set km:str [string repeat s 200]
            r set km:embstr short
            r hset km:hash f1 v1 f2 v2
            r hset km:hfe f1 v1 f2 v2
            r hexpire km:hfe 100000 fields 1 f1
            assert_equal listpackex [r object encoding km:hfe]
            r sadd km:intset 1 2 3
            set keys {km:str km:embstr km:hash km:hfe km:intset}
            foreach k $keys { r keymeta.set SNPM $k "meta-$k" }
            populate_fillers 2000
            # module metadata is serialized by the child through module
            # callbacks: nothing of these values may stay in the arena
            snap_assert_placement_clean
            set digest [debug_digest]
            r config set rdb-key-save-delay 2000
            r bgsave
            snap_wait_save_started
            # write them while pending save: the pre-write emission ships them to the child
            r append km:str more
            r set km:embstr other
            r hset km:hash f3 v3
            r hset km:hfe f3 v3
            r sadd km:intset 4
            r keymeta.set SNPM km:hash changed
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal $digest [debug_digest]
            foreach k $keys { assert_equal "meta-$k" [r keymeta.get SNPM $k] }
            snap_assert_placement_clean
            r flushall
        }

        test {Hybrid snapshot harness: templated hashes (HYBSNAP_FORK, REF form) survive a hybrid save} {
            r flushall
            r himport prepare fieldset a b c d
            r himport set tmpl:small fieldset 1 2 3 4
            r himport set tmpl:wide fieldset 1 2 3 4
            r hset tmpl:wide a [string repeat x 100]
            assert_encoding template-listpack tmpl:small
            assert_encoding template-array tmpl:wide
            populate_fillers 100
            set ref [debug_digest]
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            assert_match {*RDB looks OK*} [exec [file normalize src/redis-check-rdb] [snap_rdb_path]]
            r debug reload nosave
            assert_equal $ref [debug_digest]
            assert_equal {1 2 3 4} [r hmget tmpl:small a b c d]
            assert_equal [string repeat x 100] [r hget tmpl:wide a]
            assert_encoding template-listpack tmpl:small
            snap_assert_placement_clean
        }

        test {Hybrid snapshot harness: FLUSHALL ASYNC during the save aborts it and the next save works} {
            snap_populate_race 0 1
            r config set rdb-key-save-delay 400
            r bgsave
            snap_wait_save_started
            r flushall async
            assert_equal 0 [r dbsize]
            assert_equal 0 [s hybrid_snapshot_save_in_progress]
            snap_wait_bgsave_done
            r config set rdb-key-save-delay 0
            r set after 1
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal 1 [r dbsize]
        }

        test {Hybrid snapshot harness: passing the retained limit aborts the hybrid save, a classic save replaces it, clients never wait} {
            snap_populate_race 0 1
            # A mark the emit-ahead records of the first window cross whatever
            # the client's speed (sanitizer builds run the writes 10x slower
            # than the scan thread's sleep-based delay): 8 KB of records
            # against a 5 ms per key scan, so the thread forwards the queue
            # (at window boundaries) only every few seconds.
            r config set hybrid-snapshot-max-retained-bytes 8192
            r config set rdb-key-save-delay 5000
            r config set latency-monitor-threshold 50
            r latency reset
            set aborts0 [s hybrid_snapshot_retained_limit_aborts]
            set fallbacks0 [s hybrid_snapshot_retained_limit_fallbacks]
            set saves0 [s hybrid_snapshot_saves]
            r bgsave
            snap_wait_save_started
            # overwrite a few thousand small keys ahead of the slow scan thread:
            # each is serialized into the queue for the child (what the
            # retained limit bounds) faster than the thread forwards it
            for {set i 0} {$i < 3000} {incr i} { r set filler:$i [string repeat g 60] }
            set aborted 0
            for {set n 0} {$n < 200 && !$aborted} {incr n} {
                if {[s hybrid_snapshot_retained_limit_aborts] > $aborts0} { set aborted 1 } else { after 50 }
            }
            # restore before asserting: a failed assertion must not leave the
            # tiny mark and the delay behind for the next tests
            r config set latency-monitor-threshold 0
            r config set hybrid-snapshot-max-retained-bytes 256mb
            r config set rdb-key-save-delay 0
            assert_equal 1 $aborted
            # the same save runs again as the classic child and is the one reported
            wait_for_condition 100 50 {[s hybrid_snapshot_retained_limit_fallbacks] == $fallbacks0 + 1} else { fail "no classic save replaced the aborted one" }
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            assert_equal [expr {$saves0 + 1}] [s hybrid_snapshot_saves]
            assert_equal [expr {$aborts0 + 1}] [s hybrid_snapshot_retained_limit_aborts]
            verify_log_message 0 "*aborted at the retained limit, this one runs as the classic fork child*" 0
            assert {[s hybrid_snapshot_last_save_retained_peak] > 8192}
            verify_log_message 0 "*hybrid-snapshot-max-retained-bytes*" 0
            assert_equal {} [r latency history command]
            assert_equal [string repeat g 60] [r get filler:2999]
            set ref [debug_digest]
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal $ref [debug_digest]
        }

        test {Hybrid snapshot harness: the main thread's emit-ahead queue drains as the scan thread moves; its byte count does not drift with the emitted volume} {
            r flushall
            r config set rdbcompression no
            r debug populate 200000 ea 60
            set ref [debug_digest]
            r config set rdb-key-save-delay 40   ;# 200k keys x 40 us: about 8 s
            set aborts0 [s hybrid_snapshot_retained_limit_aborts]
            r bgsave
            snap_wait_save_started
            # 100k overwrites spread over the dataset, almost all ahead of the
            # walker: each emits its fork-instant chain into the main thread's
            # queue, which the walker forwards at every window boundary
            set rd [redis_deferring_client]
            for {set i 0} {$i < 100000} {incr i} { $rd set ea:[expr {($i * 7919) % 200000}] [string repeat y 60] }
            for {set i 0} {$i < 100000} {incr i} { $rd read }
            $rd close
            assert {[hybsnap_stat hybrid_snapshot_save_main_keys] > 50000}
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            # with the writes over, the queue empties within a few windows:
            # before the fix the figure stayed at the whole emitted volume
            # (about 7 MB here, 268 MB in run 34) and tripped the retained limit
            wait_for_condition 100 50 {[s hybrid_snapshot_save_queued_bytes] < 1000000} else {
                fail "queued bytes stuck at [s hybrid_snapshot_save_queued_bytes] after the writes stopped"
            }
            assert_equal $aborts0 [s hybrid_snapshot_retained_limit_aborts]
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal $ref [debug_digest]
            r config set rdbcompression yes
        }

        test {Hybrid snapshot harness: a stalled child fills the scan thread's queue up to the bound, the thread waits, the save completes} {
            r flushall
            # rdb compression would shrink the repeated values to a few bytes
            # each; the point is volume: 100k records of about 75 bytes, 7 MB
            r config set rdbcompression no
            set rd [redis_deferring_client]
            for {set i 0} {$i < 100000} {incr i} { $rd set q:$i [string repeat q 60] }
            for {set i 0} {$i < 100000} {incr i} { $rd read }
            # a few thousand hashtable hashes: their small KVOBJ messages must
            # not each pin a whole staging buffer in the queue
            for {set h 0} {$h < 3000} {incr h} {
                set args {}
                for {set j 0} {$j < 64} {incr j} { lappend args f$j [string repeat v 96] }
                $rd hset qh:$h {*}$args
            }
            for {set h 0} {$h < 3000} {incr h} { $rd read }
            $rd close
            assert_equal hashtable [r object encoding qh:0]
            set ref [debug_digest]
            set used0 [s used_memory]
            # 256 KB bound; the pipe itself holds 1 MB before the queue grows
            r config set hybrid-snapshot-max-queued-bytes 262144
            r config set rdb-key-save-delay 20
            set aborts0 [s hybrid_snapshot_retained_limit_aborts]
            r bgsave
            snap_wait_save_started
            set child [get_child_pid 0]
            exec kill -STOP $child
            # Observe while the child is stopped, assert after it is continued:
            # a failed assertion must never leave the child stopped (the next
            # test's abort could not reach it).
            set reached 0
            for {set n 0} {$n < 200 && !$reached} {incr n} {
                after 50
                if {[s hybrid_snapshot_save_queued_bytes] >= 262144} { set reached 1 }
            }
            # the scan thread now waits for the child instead of growing the queue
            set max_queued 0; set pings 0; set still_running 1; set max_used 0
            for {set n 0} {$n < 10} {incr n} {
                after 50
                set q [s hybrid_snapshot_save_queued_bytes]
                if {$q > $max_queued} { set max_queued $q }
                set u [s used_memory]
                if {$u > $max_used} { set max_used $u }
                if {[s hybrid_snapshot_save_in_progress] != 1} { set still_running 0 }
                if {[r ping] eq "PONG"} { incr pings }
            }
            set aborts1 [s hybrid_snapshot_retained_limit_aborts]
            exec kill -CONT $child
            r config set rdb-key-save-delay 0
            assert_equal 1 $reached
            # the thread waits at its next bucket boundary: under the delay each
            # key of that bucket is one 80 KB buffer (8 keys in one bucket: never)
            assert {$max_queued <= 262144 + 8 * 81920}
            # what the save allocates while stalled: the queue at its bound plus
            # the pooled staging buffers, not hundreds of MB of pinned buffers
            assert {$max_used - $used0 < 8 * 1024 * 1024}
            assert_equal 1 $still_running
            assert_equal 10 $pings
            assert_equal $aborts0 $aborts1
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            assert {[s hybrid_snapshot_last_save_queued_peak] >= 262144}
            assert_equal 0 [s hybrid_snapshot_save_queued_bytes]
            r config set hybrid-snapshot-max-queued-bytes 100mb
            r config set rdbcompression yes
            r debug reload nosave
            assert_equal $ref [debug_digest]
        }

        test {Hybrid snapshot harness: the queue absorbs scan output while the child serializes big fork-class values} {
            r flushall
            r config set rdbcompression no
            set rd [redis_deferring_client]
            for {set i 0} {$i < 400000} {incr i} { $rd set a:$i [string repeat a 100] }
            for {set i 0} {$i < 400000} {incr i} { $rd read }
            for {set h 0} {$h < 4} {incr h} {
                for {set i 0} {$i < 300000} {incr i 1000} {
                    set args {}
                    for {set j $i} {$j < $i + 1000} {incr j} { lappend args f$j [string repeat v 40] }
                    $rd hset bigh:$h {*}$args
                }
            }
            for {set h 0} {$h < 4} {incr h} { for {set i 0} {$i < 300000} {incr i 1000} { $rd read } }
            $rd close
            assert_equal hashtable [r object encoding bigh:0]
            set ref [debug_digest]
            r config set hybrid-snapshot-max-queued-bytes 128mb
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r config set hybrid-snapshot-max-queued-bytes 100mb
            # more than the 1 MB pipe was pending at some point: the scan thread ran ahead of the child
            assert {[s hybrid_snapshot_last_save_queued_peak] > 1048576}
            assert_equal 0 [s hybrid_snapshot_save_queued_bytes]
            r config set rdbcompression yes
            r debug reload nosave
            assert_equal $ref [debug_digest]
        }

        test {Hybrid snapshot harness: child killed mid-save, the parent recovers and the next save works} {
            snap_populate_race 0 1
            r config set rdb-key-save-delay 400
            r bgsave
            snap_wait_save_started
            set child [get_child_pid 0]
            exec kill -9 $child
            for {set n 0} {$n < 200} {incr n} { snap_random_op 0 1 }
            snap_wait_bgsave_done
            assert_equal err [s rdb_last_bgsave_status]
            assert_equal PONG [r ping]
            r config set rdb-key-save-delay 0
            # short-lived keys written during the save must be fully gone (not
            # just logically expired: DEBUG DIGEST and the RDB still see those)
            after 600
            wait_for_condition 50 100 {[r dbsize] == [llength [r keys *]]} else { fail "expired keys linger" }
            set ref [debug_digest]
            set refkeys [snap_key_digests]
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            if {[debug_digest] ne $ref} { snap_fail_with_diff $refkeys [snap_key_digests] "save after a killed child differs from the live keyspace" }
            snap_assert_placement_clean
        }

        snap_arena_test {Hybrid snapshot harness: child CoW stays flat under heavy writes versus classic BGSAVE} {
            # baseline (no writes) first: the child dirties some pages of its
            # own, a noise of about 1 MB either way; 50000 small keys put
            # the classic copy-on-write well above it
            set hy_base_small [snap_cow_run 50000 60 50 none]
            set hy_set [snap_cow_run 50000 60 50 set]
            # HYBSNAP_FORK dataset: 20000 values just over a lowered threshold, then
            # an EXPIRE storm touches every header but no value
            r config set hybrid-snapshot-small-max-bytes 256
            set hy_base_big [snap_cow_run 20000 1000 50 none]
            set hy_exp [snap_cow_run 20000 1000 50 expire]
            assert {[dict get [snap_placement] class_fork] >= 20000}
            r config set hybrid-snapshot-small-max-bytes 4096
            start_server {overrides {hybrid-snapshot no save ""}} {
                set st_base_small [snap_cow_run 50000 60 50 none]
                set st_set [snap_cow_run 50000 60 50 set]
                set st_base_big [snap_cow_run 20000 1000 50 none]
                set st_exp [snap_cow_run 20000 1000 50 expire]
            }
            set hy_dset [expr {$hy_set - $hy_base_small}]
            set st_dset [expr {$st_set - $st_base_small}]
            set hy_dexp [expr {$hy_exp - $hy_base_big}]
            set st_dexp [expr {$st_exp - $st_base_big}]
            set ::snap_cow_numbers "overwrite-storm: hybrid $hy_base_small -> $hy_set (+$hy_dset), classic $st_base_small -> $st_set (+$st_dset); expire-storm: hybrid $hy_base_big -> $hy_exp (+$hy_dexp), the classic save $st_base_big -> $st_exp (+$st_dexp)"
            if {$::verbose} { puts "CoW bytes: $::snap_cow_numbers" }
            assert {$hy_dset * 2 < $st_dset}
            assert {$hy_dexp * 2 < $st_dexp}
        }

        test {Hybrid snapshot harness: the queue the save holds for its child is not counted for eviction} {
            r flushall
            r config set rdbcompression no
            r config set maxmemory-policy allkeys-random
            populate 20000 ev: 100
            set digest [debug_digest]
            set ev0 [s evicted_keys]
            r config set hybrid-snapshot-max-queued-bytes 1mb
            r config set rdb-key-save-delay 50
            r bgsave
            snap_wait_save_started
            set child [get_child_pid 0]
            exec kill -STOP $child
            wait_for_condition 300 50 {[s hybrid_snapshot_save_queued_bytes] >= 1000000} else { exec kill -CONT $child; fail "queue did not fill" }   ;# 15 s: rdb-key-save-delay sleeps stretch under a loaded suite
            # maxmemory a little above what the dataset and the server need:
            # the queue alone would put used_memory past it
            set queued [s hybrid_snapshot_save_queued_bytes]
            r config set maxmemory [expr {[s used_memory] - $queued + 300000}]
            for {set i 0} {$i < 20} {incr i} { r ping }
            set evicted [expr {[s evicted_keys] - $ev0}]
            set size [r dbsize]
            exec kill -CONT $child
            r config set maxmemory 0
            r config set rdb-key-save-delay 0
            assert_equal 0 $evicted
            assert_equal 20000 $size
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r config set hybrid-snapshot-max-queued-bytes 100mb
            r config set rdbcompression yes
            r debug reload nosave
            assert_equal $digest [debug_digest]
        }

        foreach prealloc {yes no} {
            test "Hybrid snapshot: emit-ahead serializes only the written key, the scan skips it by its epoch (epoch-prealloc $prealloc)" {
                r config set hybrid-snapshot-epoch-prealloc $prealloc
                r flushall
                # created under the policy: with prealloc every key has an
                # epoch, without it only those with 4 free bytes in their
                # allocation; the others get one in a new allocation when
                # written ahead of the walker, with their TTL and field TTLs
                # repointed to it
                populate 20000 ea: 20
                for {set i 0} {$i < 20000} {incr i 7} { r pexpire ea:$i 100000000 }
                for {set i 0} {$i < 200} {incr i} {
                    r hset eh:$i f v g w
                    r hpexpire eh:$i 100000000 FIELDS 1 f
                }
                wait_for_condition 100 20 {![string match "*rehashing target*" [r debug htstats 9]]} else { fail "rehash did not finish" }
                set ref [debug_digest]
                r config set rdb-key-save-delay 1000000   ;# the walker stays on its first key
                r bgsave
                snap_wait_save_started
                # distinct fork-instant keys, written in place by commands that
                # keep the TTL: each is emitted ahead (one key, not its bucket),
                # but for the few in buckets the walker has read
                for {set i 0} {$i < 2000} {incr i 10} { r append ea:$i x }
                for {set i 0} {$i < 200} {incr i 2} { r hset eh:$i g x }
                assert_equal 1 [s hybrid_snapshot_save_in_progress]
                set handled [hybsnap_stat hybrid_snapshot_save_main_keys]
                assert {$handled <= 300 && $handled >= 295}
                if {$prealloc} {
                    assert_equal 0 [hybsnap_stat hybrid_snapshot_save_epoch_reallocs]
                } else {
                    assert {[hybsnap_stat hybrid_snapshot_save_epoch_reallocs] > 0}
                }
                # the TTLs follow a key given an epoch in a new allocation
                assert {[r pttl ea:0] > 0}
                assert {[r hpttl eh:0 FIELDS 1 f] > 0}
                r pexpire ea:0 200000000
                r hpexpire eh:0 200000000 FIELDS 1 f
                r config set rdb-key-save-delay 0
                snap_wait_bgsave_done
                assert_equal ok [s rdb_last_bgsave_status]
                assert {[r pttl ea:0] > 100000000}
                r debug reload nosave
                assert_equal $ref [debug_digest]
                r config set hybrid-snapshot-epoch-prealloc yes
            }
        }

        test {Hybrid snapshot: keys given an epoch in a new allocation keep their TTL and field TTLs, active expiry reaches them after the save} {
            # without prealloc a key written ahead of the walker may move to a
            # new allocation; db->expires and db->subexpires must follow it.
            # Only active expiry walks those structures, so the keys are not
            # touched again after the save
            r config set hybrid-snapshot-epoch-prealloc no
            r flushall
            set at [expr {[clock milliseconds] + 8000}]
            populate 5000 xa: 20
            for {set i 0} {$i < 5000} {incr i 5} { r pexpireat xa:$i $at }
            for {set i 0} {$i < 300} {incr i} {
                r hset xh:$i f v g w
                r hpexpireat xh:$i $at FIELDS 1 f
            }
            for {set i 0} {$i < 20} {incr i} {
                r hset xhb:$i {*}[snap_seq_pairs f 200]   ;# hashtable encoding
                r hpexpireat xhb:$i $at FIELDS 1 f1
            }
            set keys0 [s expired_keys]
            set subkeys0 [s expired_subkeys]
            r config set rdb-key-save-delay 1000000   ;# the walker stays on its first key
            r bgsave
            snap_wait_save_started
            for {set i 0} {$i < 5000} {incr i 5} { r append xa:$i x }
            for {set i 0} {$i < 300} {incr i} { r hset xh:$i g x }
            for {set i 0} {$i < 20} {incr i} { r hset xhb:$i f0 y }
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            assert {[hybsnap_stat hybrid_snapshot_save_epoch_reallocs] > 0}
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            wait_for_condition 200 100 {
                [s expired_keys] - $keys0 == 1000 && [s expired_subkeys] - $subkeys0 == 320
            } else {
                fail "active expiry missed keys: [expr {[s expired_keys] - $keys0}] of 1000 keys, [expr {[s expired_subkeys] - $subkeys0}] of 320 fields"
            }
            assert_equal [expr {5000 - 1000 + 320}] [r dbsize]
            r config set hybrid-snapshot-epoch-prealloc yes
        }

        test {Hybrid snapshot: a string that a reply still references gets its epoch in a new allocation and keeps one owner} {
            # a GET reply of 16 KB and up references the key's object instead of
            # copying it; a write of the key during a save emits it ahead and,
            # with no room for the epoch, moves it to a copy
            r config set hybrid-snapshot-epoch-prealloc no
            r config set hybrid-snapshot-small-max-bytes 32768
            r flushall
            # a command sent in several writes stalls 40 ms on a delayed ACK
            fconfigure [r channel] -buffersize 1000000
            populate 20000 rf: 20
            set val [string repeat abcdefgh 2500]    ;# 20000 bytes: in the arena
            set big [string repeat ABCDEFGH 64000]   ;# 512000 bytes: outside it
            # key names of 6..21 bytes: some allocations have no room for the epoch
            set fast {}
            set slow {}
            for {set i 0} {$i < 64} {incr i} {
                lappend fast [format "rc%0*d" [expr {4 + $i % 16}] $i]
                lappend slow [format "rs%0*d" [expr {4 + $i % 16}] $i]
            }
            foreach k $fast { r set $k $val }
            foreach k $slow { r set $k $big }
            set ref [debug_digest]
            # 10 ms a key: the walker stays near its start, and the child, which
            # sleeps the same for each big value, still ends in time
            r config set rdb-key-save-delay 10000
            r bgsave
            snap_wait_save_started
            # the reply and the write in one EXEC: the reply still holds its reference
            foreach k $fast {
                r multi
                r get $k
                r persist $k
                assert {[lindex [r exec] 0] eq $val}
            }
            # a client that does not read: 32 MB of replies stay queued with their references
            set rd [redis_deferring_client]
            r config resetstat
            foreach k $slow { $rd get $k }
            wait_for_condition 100 20 {[string match "calls=64,*" [cmdrstat get r]]} else { fail "the GETs were not served" }
            foreach k $slow { r persist $k }
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            assert {[hybsnap_stat hybrid_snapshot_save_epoch_reallocs] > 0}
            # new keys of the same sizes would take an allocation freed under a reply
            for {set i 0} {$i < 256} {incr i} { r set [format "rn%0*d" [expr {4 + $i % 16}] $i] $val }
            foreach k $slow { assert {[$rd read] eq $big} }
            $rd close
            # one owner again: 2 here is a reference nobody will drop
            wait_for_condition 50 20 {[r object refcount [lindex $slow end]] == 1} else { fail "a reply reference was not dropped" }
            foreach k [concat $fast $slow] { assert_equal 1 [r object refcount $k] }
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal $ref [debug_digest]
            fconfigure [r channel] -buffersize 4096
            r config set hybrid-snapshot-small-max-bytes 4096
            r config set hybrid-snapshot-epoch-prealloc yes
        }

        foreach prealloc {yes no} {
            test "Hybrid snapshot: keys rebuilt during the save (RENAME, MOVE, COPY, RESTORE, SET, EXPIRE) reload with the fork instant, none twice (epoch-prealloc $prealloc)" {
                r config set hybrid-snapshot-epoch-prealloc $prealloc
                r flushall
                set multidb [expr {!$::singledb}]
                if {$multidb} {
                    # db 12 is scanned after db 9: a key moved or copied there
                    # during the save must be skipped by its epoch
                    r select 12
                    for {set i 0} {$i < 20} {incr i} { r set seed:$i v }
                    r select 9
                }
                populate 20000 rb: 20
                for {set i 0} {$i < 20000} {incr i 50} { r pexpire rb:$i 100000000 }
                wait_for_condition 100 20 {![string match "*rehashing target*" [r debug htstats 9]]} else { fail "rehash did not finish" }
                set ref [debug_digest]
                set refkeys [snap_key_digests]
                r config set rdb-key-save-delay 1000000   ;# the walker stays on its first key
                r bgsave
                snap_wait_save_started
                # rb:$i is stamped first (emitted ahead, then written in place);
                # its neighbour rb:$p is still pending save when it is rebuilt
                for {set i 0} {$i < 1200} {incr i 10} { r append rb:$i x }
                for {set i 0} {$i < 1200} {incr i 10} {
                    set p [expr {$i + 5}]
                    foreach k [list rb:$i rb:$p] {
                        switch [expr {($i / 10) % 6}] {
                            0 { r rename $k rn:$k }
                            1 { if {$multidb} { r move $k 12 } else { r del $k } }
                            2 {
                                r copy $k cp:$k
                                if {$multidb} { r copy $k $k db 12 }
                            }
                            3 { r restore $k 0 [r dump $k] replace }
                            4 { r set $k y ex 100000 }
                            5 { r expire $k 200000 }
                        }
                    }
                }
                assert_equal 1 [s hybrid_snapshot_save_in_progress]
                assert {[hybsnap_stat hybrid_snapshot_save_main_keys] >= 120}
                r config set rdb-key-save-delay 0
                snap_wait_bgsave_done
                assert_equal ok [s rdb_last_bgsave_status]
                r debug reload nosave
                if {[debug_digest] ne $ref} { snap_fail_with_diff $refkeys [snap_key_digests] "keys rebuilt during the save" }
                r config set hybrid-snapshot-epoch-prealloc yes
            }
        }

        test {Hybrid snapshot: epochs left by ten earlier saves (seven aborted) are fork-instant to the next one, reload equal} {
            r flushall
            populate 5000 ep: 20
            for {set k 0} {$k < 10} {incr k} {
                # alternate the policies: stamps in place and in new allocations
                r config set hybrid-snapshot-epoch-prealloc [expr {$k % 2 ? "no" : "yes"}]
                r config set rdb-key-save-delay 1000000   ;# the walker stays on its first key
                r bgsave
                snap_wait_save_started
                # this save's epoch: keys stamped ahead of the walker, keys born under it
                for {set i [expr {$k * 100}]} {$i < $k * 100 + 100} {incr i 5} { r append ep:$i x }
                for {set j 0} {$j < 20} {incr j} { r set new$k:$j v$k }
                r del ep:[expr {$k * 100 + 1}]   ;# a pending key deleted
                assert {[hybsnap_stat hybrid_snapshot_save_main_keys] >= 18}   ;# of 21 fork-instant keys written: all but those in buckets the walker has read
                if {$k % 3 == 2} {
                    r config set rdb-key-save-delay 0
                    snap_wait_bgsave_done
                    assert_equal ok [s rdb_last_bgsave_status]
                } else {
                    exec kill -9 [get_child_pid 0]
                    r config set rdb-key-save-delay 0
                    snap_wait_bgsave_done
                    assert_equal err [s rdb_last_bgsave_status]
                }
            }
            r config set hybrid-snapshot-epoch-prealloc yes
            set ref [debug_digest]
            set refkeys [snap_key_digests]
            # the next save must take every earlier stamp for fork-instant: the
            # scan emits those keys, and a write ahead of it emits them first
            r config set rdb-key-save-delay 1000000
            r bgsave
            snap_wait_save_started
            for {set k 0} {$k < 10} {incr k} {
                r append ep:[expr {$k * 100}] y
                r append new$k:0 y
            }
            assert {[hybsnap_stat hybrid_snapshot_save_main_keys] >= 10}
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            if {[debug_digest] ne $ref} { snap_fail_with_diff $refkeys [snap_key_digests] "save after ten earlier saves" }
        }

        if {!$::singledb} {
            # The largest table of db's main dict: the main table, or the
            # rehashing target while it rehashes.
            proc snap_db_table_size {db} {
                set max 0
                foreach {-> n} [regexp -all -inline {table size: (\d+)} [r debug htstats $db]] {
                    if {$n > $max} { set max $n }
                }
                return $max
            }

            test {Hybrid snapshot: a dict the walker finished and one it has not reached grow and shrink during the save, the reload is equal} {
                r flushall
                r select 2
                for {set i 0} {$i < 4} {incr i} { r set done:$i v }   ;# scanned first: done within milliseconds
                r select 12
                for {set i 0} {$i < 4} {incr i} { r set pend:$i v }   ;# scanned last: pending throughout
                r select 9
                populate 20000 mid: 20                                ;# the walker spends the save here
                wait_for_condition 100 20 {![string match "*rehashing target*" [r debug htstats 9]]} else { fail "rehash did not finish" }
                set ref [debug_digest]
                r config set rdb-key-save-delay 1000   ;# about 20 s for db 9
                r bgsave
                snap_wait_save_started
                wait_for_condition 100 50 {[s hybrid_snapshot_save_keys_nofork] + [s hybrid_snapshot_save_keys_fork] >= 5} else { fail "the walker did not pass db 2" }
                set size2 [snap_db_table_size 2]
                set size12 [snap_db_table_size 12]
                # a pending seed stamped before its dict rehashes: the stamp moves with it
                r select 12
                r append pend:0 x
                foreach db {2 12} {
                    r select $db
                    for {set i 0} {$i < 3000} {incr i} { r set grow:$i v }
                    set grown($db) [snap_db_table_size $db]
                    for {set i 0} {$i < 3000} {incr i} { r del grow:$i }
                    for {set i 0} {$i < 1000} {incr i} { r exists pend:0 }   ;# steps the rehash
                    set shrunk($db) [snap_db_table_size $db]
                }
                r select 2
                r append done:0 x   ;# behind the walker: a plain write
                r select 9
                assert_equal 1 [s hybrid_snapshot_save_in_progress]
                foreach {db size} [list 2 $size2 12 $size12] {
                    assert_morethan $grown($db) $size
                    assert_lessthan $shrunk($db) $grown($db)
                }
                r config set rdb-key-save-delay 0
                snap_wait_bgsave_done
                assert_equal ok [s rdb_last_bgsave_status]
                r debug reload nosave
                assert_equal $ref [debug_digest]
            }
        }

        # Active defrag pauses while a child runs, and a hybrid save has one for
        # its whole life, so defrag meets stamped keys only between saves. It
        # moves a kvobj with its whole allocation (activeDefragKvobj): the epoch
        # at the tail must move with it, or the next save reads garbage there
        # and skips the key.
        if {[string match {*jemalloc*} [s mem_allocator]] && [r debug mallctl arenas.page] <= 8192} {
            foreach prealloc {yes no} {
                test "Hybrid snapshot: active defrag moves stamped keys between saves and pauses during one; the next save under writes reloads equal (epoch-prealloc $prealloc)" {
                    r config set hybrid-snapshot-epoch-prealloc $prealloc
                    r config set activedefrag no
                    r flushall
                    populate 100000 df: 20    ;# EMBSTR
                    populate 40000 dr: 150    ;# RAW: a separate value
                    for {set i 0} {$i < 2000} {incr i} { r hset dh:$i f v g w }
                    # the first save stamps every 7th key ahead of the walker
                    r config set rdb-key-save-delay 1000000   ;# the walker stays on its first key
                    r bgsave
                    snap_wait_save_started
                    set rd [redis_deferring_client]
                    set n 0
                    for {set i 0} {$i < 100000} {incr i 7} { $rd append df:$i x; incr n }
                    for {set i 0} {$i < 40000} {incr i 7} { $rd append dr:$i x; incr n }
                    for {set i 0} {$i < 2000} {incr i 7} { $rd hset dh:$i f x; incr n }
                    for {set i 0} {$i < $n} {incr i} { $rd read }
                    assert_equal 1 [s hybrid_snapshot_save_in_progress]
                    assert {[hybsnap_stat hybrid_snapshot_save_main_keys] >= $n * 9 / 10}   ;# all but those in buckets the walker has read
                    if {$prealloc eq "no"} { assert {[hybsnap_stat hybrid_snapshot_save_epoch_reallocs] > 0} }
                    r config set rdb-key-save-delay 0
                    snap_wait_bgsave_done
                    assert_equal ok [s rdb_last_bgsave_status]
                    # fragment: keep one key in four, stamped ones among them
                    set n 0
                    for {set i 0} {$i < 100000} {incr i} { if {$i % 4} { $rd del df:$i; incr n } }
                    for {set i 0} {$i < 40000} {incr i} { if {$i % 4} { $rd del dr:$i; incr n } }
                    for {set i 0} {$i < $n} {incr i} { $rd read }
                    after 120   ;# serverCron updates the info every 100 ms
                    assert {[s allocator_frag_ratio] >= 1.3}
                    set hits0 [s active_defrag_hits]
                    set hz [lindex [r config get hz] 1]
                    r config set hz 100
                    r config set active-defrag-threshold-lower 5
                    r config set active-defrag-ignore-bytes 1mb
                    r config set active-defrag-cycle-min 65
                    r config set active-defrag-cycle-max 75
                    r config set activedefrag yes
                    wait_for_condition 100 50 {[s active_defrag_hits] - $hits0 > 1000} else { fail "defrag moved nothing: [s active_defrag_hits]" }
                    # the second save starts while defrag may still run; the
                    # stamps of the first are fork-instant to it
                    set ref [debug_digest]
                    set refkeys [snap_key_digests]
                    r config set rdb-key-save-delay 100
                    r bgsave
                    snap_wait_save_started
                    set hits1 [s active_defrag_hits]
                    set n 0
                    for {set i 0} {$i < 100000} {incr i 4} {
                        switch [expr {$i % 5}] {
                            0 { $rd append df:$i y }
                            1 { $rd del df:$i }
                            2 { $rd set df:$i [string repeat z 150] }
                            3 { $rd expire df:$i 100000 }
                            4 { $rd rename df:$i dn:$i }
                        }
                        incr n
                    }
                    for {set i 0} {$i < 40000} {incr i 4} { $rd append dr:$i y; $rd set dnew:$i v; incr n 2 }
                    for {set i 0} {$i < $n} {incr i} { $rd read }
                    $rd close
                    assert_equal 1 [s hybrid_snapshot_save_in_progress]
                    assert_equal $hits1 [s active_defrag_hits]   ;# paused while the save runs
                    r config set rdb-key-save-delay 0
                    snap_wait_bgsave_done
                    assert_equal ok [s rdb_last_bgsave_status]
                    r config set activedefrag no
                    r config set hz $hz
                    r debug reload nosave
                    if {[debug_digest] ne $ref} { snap_fail_with_diff $refkeys [snap_key_digests] "save after defrag" }
                    r config set hybrid-snapshot-epoch-prealloc yes
                }
            }
        }

        test {Hybrid snapshot harness: a crash in the hybrid child writes a full report without the keyspace sections; the classic child keeps them} {
            r flushall
            populate 20000 cr: 60
            # the fast memory test of the crash report is not under test here
            # and faults in sanitizer builds (ASan's shadow mappings)
            r config set crash-memcheck-enabled no
            set keyspace0 [count_log_message 0 "# Keyspace"]
            r config set rdb-key-save-delay 300
            r bgsave
            snap_wait_save_started
            set child [get_child_pid 0]
            exec kill -SEGV $child
            snap_wait_bgsave_done
            r config set rdb-key-save-delay 0
            assert_equal err [s rdb_last_bgsave_status]
            wait_for_condition 50 100 {[count_log_message 0 "INFO OUTPUT"] >= 1} else { fail "no crash report from the child" }
            # the whole report, not the reduced one of a handler that faulted again
            assert_equal 0 [count_log_message 0 "Crashed running signal handler"]
            assert {[count_log_message 0 "hybrid save child: INFO memory, keyspace, keysizes and hotkeys skipped"] >= 1}
            assert_equal $keyspace0 [count_log_message 0 "# Keyspace"]
            # the classic child has the keyspace mapped and prints it (off holds
            # until restart: on a server of its own)
            start_server {overrides {hybrid-snapshot yes save "" crash-memcheck-enabled no}} {
                populate 20000 cr: 60
                r config set hybrid-snapshot no
                r config set rdb-key-save-delay 300
                r bgsave
                wait_for_condition 100 50 {[s rdb_bgsave_in_progress] == 1} else { fail "classic save not started" }
                exec kill -SEGV [get_child_pid 0]
                wait_for_condition 300 100 {[s rdb_bgsave_in_progress] == 0} else { fail "classic save did not end" }
                wait_for_condition 50 100 {[count_log_message 0 "# Keyspace"] == 1} else { fail "the classic child's report has no Keyspace section" }
                assert_equal 0 [count_log_message 0 "Crashed running signal handler"]
            }
            r config set crash-memcheck-enabled yes
            set digest [debug_digest]
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal $digest [debug_digest]
        }

        foreach preamble {yes no} {
        # The datatype test module has no aof_rewrite callback: a command-form
        # rewrite of its keys fails, in the classic save as here, so the preamble-off run
        # leaves module keys out.
        set module [expr {$preamble eq "yes"}]
        test "Hybrid snapshot harness: BGREWRITEAOF (aof-use-rdb-preamble $preamble) under writes goes through the hybrid scan, the AOF replays to the live keyspace, a killed child fails it cleanly" {
            r flushall
            r config set aof-use-rdb-preamble $preamble
            snap_populate_race 0 $module
            r config set appendonly yes
            waitForBgrewriteaof r   ;# the rewrite that turning it on starts
            set saves0 [s hybrid_snapshot_saves]
            r config set rdb-key-save-delay 400
            r bgrewriteaof
            snap_wait_save_started
            for {set n 0} {$n < 300} {incr n} { snap_random_op 0 $module }
            r config set rdb-key-save-delay 0
            waitForBgrewriteaof r
            assert_equal ok [s aof_last_bgrewrite_status]
            assert_equal [expr {$saves0 + 1}] [s hybrid_snapshot_saves]
            after 600
            wait_for_condition 50 100 {[r dbsize] == [llength [r keys *]]} else { fail "expired keys linger" }
            set live [debug_digest]
            set livekeys [snap_key_digests]
            r debug loadaof
            if {[debug_digest] ne $live} { snap_fail_with_diff $livekeys [snap_key_digests] "the AOF (hybrid base + incr) differs from the live keyspace" }
            # a child killed mid-rewrite: the rewrite fails, the previous base stays, the next one works
            r config set rdb-key-save-delay 400
            r bgrewriteaof
            snap_wait_save_started
            exec kill -9 [get_child_pid 0]
            wait_for_condition 300 100 {[s aof_rewrite_in_progress] == 0 && [s hybrid_snapshot_save_in_progress] == 0} else { fail "rewrite did not end" }
            assert_equal err [s aof_last_bgrewrite_status]
            r config set rdb-key-save-delay 0
            set live [debug_digest]
            r bgrewriteaof
            waitForBgrewriteaof r
            assert_equal ok [s aof_last_bgrewrite_status]
            r debug loadaof
            assert_equal $live [debug_digest]
            r config set appendonly no
            snap_assert_placement_clean
        }
        }
        r config set aof-use-rdb-preamble yes

        test {Hybrid snapshot harness: BGREWRITEAOF without the preamble over three dbs emits SELECT only on a db change, the AOF reloads} {
            r config set aof-use-rdb-preamble no
            r flushall
            foreach db {0 1 2} {
                r select $db
                for {set i 0} {$i < 500} {incr i} { r set d$db:k$i v$i }
                r rpush d$db:big {*}[lrepeat 3000 x]        ;# a fork-class value per db: its record travels on the big channel
                r hset d$db:h {*}[snap_seq_pairs f 600]
            }
            r select 9
            r config set appendonly yes
            waitForBgrewriteaof r
            r config set rdb-key-save-delay 300
            r bgrewriteaof
            snap_wait_save_started
            for {set n 0} {$n < 300} {incr n} {
                set db [expr {$n % 3}]
                r select $db
                r set d$db:w$n $n
                if {$n % 7 == 0} { r del d$db:k[randomInt 500] }
            }
            r select 9
            r config set rdb-key-save-delay 0
            waitForBgrewriteaof r
            assert_equal ok [s aof_last_bgrewrite_status]
            set live [debug_digest]
            r debug loadaof
            assert_equal $live [debug_digest]
            set selects [snap_aof_select_sequence [snap_aof_base_file]]
            assert {[llength $selects] >= 3}
            set cur -1
            foreach db $selects { assert {$db != $cur}; set cur $db }
            assert_equal {0 1 2} [lsort -unique $selects]
            r config set appendonly no
            r config set aof-use-rdb-preamble yes
        }

        test {Hybrid snapshot harness: ten saves aborted by a killed child, then one that completes, reload equal} {
            snap_populate_race 0 1
            for {set k 0} {$k < 10} {incr k} {
                r config set rdb-key-save-delay 400
                r bgsave
                snap_wait_save_started
                exec kill -9 [get_child_pid 0]
                for {set n 0} {$n < 50} {incr n} { snap_random_op 0 1 }
                snap_wait_bgsave_done
                assert_equal err [s rdb_last_bgsave_status]
            }
            r config set rdb-key-save-delay 0
            after 600
            wait_for_condition 50 100 {[r dbsize] == [llength [r keys *]]} else { fail "expired keys linger" }
            set ref [debug_digest]
            set refkeys [snap_key_digests]
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            if {[debug_digest] ne $ref} { snap_fail_with_diff $refkeys [snap_key_digests] "save after ten aborted saves differs from the live keyspace" }
            snap_assert_placement_clean
        }

        test {Hybrid snapshot harness: a key created at the address of one deleted during the save (address reuse) reloads with the fork-instant key} {
            r flushall
            r config set rdbcompression no
            for {set i 0} {$i < 3000} {incr i} { r set ar:$i [string repeat x 40] }
            set digest [debug_digest]
            r config set rdb-key-save-delay 1500
            r bgsave
            snap_wait_save_started
            # A key the scan already passed is freed at once on DEL and its
            # slot is the first the allocator hands out again for the same
            # size; a key still pending save is retained until its bucket is scanned,
            # so its address cannot come back. Scan order is bucket order, so
            # walking the keys in creation order meets both kinds.
            set reused 0
            for {set i 0} {$i < 3000 && $reused == 0} {incr i} {
                set old [snap_addr_of ar:$i]
                r del ar:$i
                r set nw:$i [string repeat y 40]
                if {[snap_addr_of nw:$i] eq $old && [s hybrid_snapshot_save_in_progress] == 1} { set reused 1 }
            }
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            # jemalloc hands a freed slot straight back; a sanitizer build (libc
            # malloc with a quarantine) never does, and then this only checks
            # that the churn reloads right
            if {[string match jemalloc* [s mem_allocator]]} { assert_equal 1 $reused }
            r debug reload nosave
            assert_equal $digest [debug_digest]
            r config set rdbcompression yes
            snap_assert_placement_clean
        }

        test {Hybrid snapshot harness: read commands that write the value in place (PFCOUNT cache, XREADGROUP consumer state) during the save keep the fork instant} {
            r flushall
            for {set i 0} {$i < 300} {incr i} { r pfadd hll:$i a$i b$i c$i d$i }
            set big {}
            for {set j 0} {$j < 3000} {incr j} { lappend big e$j }
            r pfadd hlldense {*}$big
            for {set i 0} {$i < 100} {incr i} {
                r xadd st:$i * f v
                r xadd st:$i * f w
                r xgroup create st:$i g 0
            }
            set digest [debug_digest]
            r config set rdb-key-save-delay 5000
            r bgsave
            snap_wait_save_started
            for {set i 0} {$i < 300} {incr i} { r pfcount hll:$i }
            r pfcount hlldense
            for {set i 0} {$i < 100} {incr i} { r xreadgroup GROUP g c1 COUNT 1 STREAMS st:$i > }
            # the reads changed the live values (cached cardinalities, pending entries)
            assert {[debug_digest] ne $digest}
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal $digest [debug_digest]
            snap_assert_placement_clean
        }

        test {Hybrid snapshot harness: a child killed after it started writing leaves the previous dump untouched and loadable} {
            r flushall
            r config set rdbcompression no
            populate 20000 fp: 60
            set ref [debug_digest]
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            set dir [lindex [r config get dir] 1]
            set dump [file join $dir [lindex [r config get dbfilename] 1]]
            set md5 [lindex [exec md5sum $dump] 0]
            populate 20000 fq: 60
            r config set rdb-key-save-delay 200
            r bgsave
            snap_wait_save_started
            set child [get_child_pid 0]
            set tmp [file join $dir temp-$child.rdb]
            wait_for_condition 100 50 {[file exists $tmp] && [file size $tmp] > 100000} else { fail "the child wrote nothing" }
            exec kill -9 $child
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal err [s rdb_last_bgsave_status]
            assert_equal $md5 [lindex [exec md5sum $dump] 0]
            wait_for_condition 50 100 {![file exists $tmp]} else { fail "temp file left behind" }
            r debug reload nosave
            assert_equal $ref [debug_digest]
            r config set rdbcompression yes
        }

        test {Hybrid snapshot harness: FLUSHALL while the scan thread waits at the queue bound (child stopped) returns at once and the next save works} {
            r flushall
            r config set rdbcompression no
            populate 60000 cb: 60
            r config set hybrid-snapshot-max-queued-bytes 1mb
            r config set rdb-key-save-delay 20
            r bgsave
            snap_wait_save_started
            set child [get_child_pid 0]
            exec kill -STOP $child
            wait_for_condition 300 50 {[s hybrid_snapshot_save_queued_bytes] >= 1000000} else { exec kill -CONT $child; fail "queue did not fill" }   ;# 15 s: rdb-key-save-delay sleeps stretch under a loaded suite
            after 200   ;# the scan thread is in its bound wait now
            set t0 [clock milliseconds]
            r flushall
            set dt [expr {[clock milliseconds] - $t0}]
            exec kill -CONT $child
            r config set rdb-key-save-delay 0
            r config set hybrid-snapshot-max-queued-bytes 100mb
            assert {$dt < 3000}
            snap_wait_bgsave_done
            assert_equal 0 [r dbsize]
            populate 1000 cc: 10
            set digest [debug_digest]
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal $digest [debug_digest]
            r config set rdbcompression yes
        }

        test {Hybrid snapshot harness: SHUTDOWN NOSAVE during a save exits cleanly} {
            start_server {overrides {hybrid-snapshot yes save "" repl-diskless-sync no}} {
                set pid [srv 0 pid]
                snap_populate_race 0 0
                r config set rdb-key-save-delay 400
                r bgsave
                snap_wait_save_started
                catch {r shutdown nosave}
                wait_for_condition 100 50 {![process_is_alive $pid]} else { fail "server did not exit" }
                assert_equal 0 [count_log_message 0 "crashed by signal"]
            }
        }

        test {Hybrid snapshot harness: SHUTDOWN NOSAVE while the scan thread waits at the queue bound (child stopped) exits cleanly} {
            start_server {overrides {hybrid-snapshot yes save "" repl-diskless-sync no}} {
                set pid [srv 0 pid]
                r config set rdbcompression no
                populate 60000 sb: 60
                r config set hybrid-snapshot-max-queued-bytes 1mb
                r config set rdb-key-save-delay 20
                r bgsave
                snap_wait_save_started
                set child [get_child_pid 0]
                exec kill -STOP $child
                wait_for_condition 300 50 {[s hybrid_snapshot_save_queued_bytes] >= 1000000} else { exec kill -CONT $child; fail "queue did not fill" }   ;# 15 s: rdb-key-save-delay sleeps stretch under a loaded suite
                after 200
                # The stopped child holds this connection's socket open (a fork
                # child inherits the client sockets), so a reply would never
                # come: send SHUTDOWN without waiting for one.
                set rd [redis_deferring_client]
                $rd shutdown nosave
                wait_for_condition 100 50 {![process_is_alive $pid]} else { exec kill -CONT $child; fail "server did not exit" }
                assert_equal 0 [count_log_message 0 "crashed by signal"]
                # the stopped child is an orphan with a pending SIGUSR1: let it go
                catch {exec kill -CONT $child}
                wait_for_condition 100 50 {![process_is_alive $child]} else { catch {exec kill -9 $child}; fail "child did not exit" }
                catch {$rd close}
            }
        }
    }
}

start_cluster 1 0 {tags {"snapshot cluster external:skip"} overrides {hybrid-snapshot yes save "" repl-diskless-sync no}} {
    if {[snap_hybrid_supported]} {
        test {Hybrid snapshot harness (cluster mode): per-slot progress is exposed} {
            snap_populate_race 0 0
            r config set rdb-key-save-delay 400
            r bgsave
            snap_wait_save_started
            assert {[s hybrid_snapshot_save_dicts_total] > 1}
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
        }

        test {Hybrid snapshot harness (cluster mode): a slot written before the scan reaches it grows and shrinks} {
            r flushall
            r config set rdbcompression no
            # a slot the walker reaches last (high index), non-empty at the fork
            # instant so that it is a real slot of the save, not DONE at freeze
            set tag ""
            for {set i 0} {$i < 200} {incr i} {
                if {[r cluster keyslot "{g$i}"] > 16000} { set tag "{g$i}"; break }
            }
            assert {$tag ne ""}
            for {set i 0} {$i < 4} {incr i} { r set "$tag:seed$i" v }
            populate 30000 cl: 20
            set digest [debug_digest]
            r config set rdb-key-save-delay 150   ;# about 4.5 s for 30k keys: the high slot waits
            r bgsave
            snap_wait_save_started
            # 600 keys into the unreached slot: its dict expands from 4 buckets
            # several times while the save runs, with the fork-instant seeds
            # still pending save
            for {set i 0} {$i < 600} {incr i} { r set "$tag:$i" v }
            # a seed written ahead of the walker: emitted, then in place
            r append "$tag:seed0" x
            # and back down: the dict shrinks while the save holds it
            for {set i 0} {$i < 600} {incr i} { r del "$tag:$i" }
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal $digest [debug_digest]   ;# the seeds, none of the 600
            r config set rdbcompression yes
        }

        test {Hybrid snapshot harness (cluster mode): keys written into a slot empty at the fork instant never reach the snapshot} {
            r flushall
            populate 30000 cl: 20
            # a high slot (the walker reaches it last) with no key at the fork
            # instant: its dict does not exist yet, nothing in it is pending save
            set tag ""
            for {set i 0} {$i < 400} {incr i} {
                set slot [r cluster keyslot "{e$i}"]
                if {$slot > 16000 && [r cluster countkeysinslot $slot] == 0} { set tag "{e$i}"; break }
            }
            assert {$tag ne ""}
            set digest [debug_digest]
            r config set rdb-key-save-delay 150   ;# about 4.5 s for 30k keys
            r bgsave
            snap_wait_save_started
            for {set i 0} {$i < 300} {incr i} { r set "$tag:$i" v }
            assert_equal 1 [s hybrid_snapshot_save_in_progress]
            r config set rdb-key-save-delay 0
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            r debug reload nosave
            assert_equal $digest [debug_digest]   ;# the 30k, none of the 300
            assert_equal 0 [r exists "$tag:0"]
        }

        test {Hybrid snapshot harness (cluster mode): randomized writers race the per-slot scan} {
            snap_race_iteration 400 0 0
        }
    }
}

# The save holds a reference on every fork-instant slot dict until
# it completes the slot. The background trim of atomic slot migration moves
# the migrated slots' dicts out of the keyspace (kvstoreMoveDict) and frees
# them on BIO; under a save it waits for the save to let go of them
#, and the dump holds the fork instant. The source's own
# snapshot for the migration is a child, so the trim can only meet a save that
# started during the streaming phase: the fail point below holds the source in
# that phase. The scan goes up the slots: the migrated upper half is the part
# it reaches last.
proc snap_all_slots_to_node0 {masters} {
    R 0 cluster addslotsrange 0 16383
}
# keys in node n's keyspace, the slots it does not serve included
proc snap_raw_keys {n} {
    if {![regexp {db0:keys=(\d+)} [R $n info keyspace] -> k]} { return 0 }
    return $k
}
start_cluster 2 0 {tags {"snapshot cluster external:skip"} overrides {hybrid-snapshot yes save "" repl-diskless-sync no cluster-node-timeout 60000}} {
    if {[snap_hybrid_supported]} {
        test {Hybrid snapshot harness (cluster mode): the trim of slots migrated during a save waits for the save to pass them; the dump holds them} {
            set nkeys 3000
            for {set i 0} {$i < $nkeys} {incr i} { R 0 set "key:$i" v }
            assert_equal $nkeys [R 0 dbsize]
            # Hold the source in the streaming phase (after its snapshot child exited) ...
            R 0 debug asm-failpoint migrate-main-channel handoff-prep
            set task_id [R 1 CLUSTER MIGRATION IMPORT 8192 16383]
            wait_for_condition 1000 10 {
                [regexp {state send-(bulk-and-)?stream} [R 0 CLUSTER MIGRATION STATUS ID $task_id]] &&
                [status [Rn 0] rdb_bgsave_in_progress] == 0 && [status [Rn 0] hybrid_snapshot_save_in_progress] == 0
            } else { fail "the migration did not reach the streaming phase: [R 0 CLUSTER MIGRATION STATUS ID $task_id]" }
            # ... start a slow hybrid save there, then let the migration hand off and trim.
            R 0 config set rdb-key-save-delay 2000   ;# about 6 s for 3000 keys
            R 0 bgsave
            wait_for_condition 100 50 {[status [Rn 0] hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            R 0 debug keysizes-hist-assert 1   ;# recount the histograms after every command
            R 0 debug asm-failpoint "" ""
            wait_for_asm_done
            assert_equal 1 [status [Rn 0] hybrid_snapshot_save_in_progress]   ;# the migration ended under the save
            set moved [R 1 dbsize]
            assert {$moved > 0 && $moved < $nkeys}
            # The trim waits: the migrated keys are still here, not served, not counted.
            wait_for_log_messages 0 {"*Background trim for slots * waits for a hybrid save that still reads them*"} 0 100 50
            assert_equal 1 [CI 0 cluster_slot_migration_bg_trim_save_wait]
            assert {[status [Rn 0] hybrid_snapshot_save_dicts_done] < [status [Rn 0] hybrid_snapshot_save_dicts_total]}
            assert_equal $nkeys [snap_raw_keys 0]
            assert_equal [expr {$nkeys - $moved}] [R 0 dbsize]
            # A write pause holds the trim once the save lets go, as it holds a
            # pending or an active trim (no key deletions while writes are paused).
            R 0 client pause 60000 write
            R 0 config set rdb-key-save-delay 0
            wait_for_condition 300 100 {
                [status [Rn 0] rdb_bgsave_in_progress] == 0 && [status [Rn 0] hybrid_snapshot_save_in_progress] == 0
            } else { fail "hybrid snapshot did not finish" }
            assert_equal ok [status [Rn 0] rdb_last_bgsave_status]
            wait_for_log_messages 0 {"*Background trims a hybrid save let go of are blocked since pause action is in effect*"} 0 100 50
            after 200
            assert_equal 1 [CI 0 cluster_slot_migration_bg_trim_save_wait]
            assert_equal $nkeys [snap_raw_keys 0]
            R 0 client unpause
            # Then the stock background trim: the save held none of the moved dicts.
            wait_for_condition 100 50 {
                [CI 0 cluster_slot_migration_bg_trim_save_wait] == 0 && [snap_raw_keys 0] == $nkeys - $moved
            } else { fail "the deferred trim did not run" }
            assert_equal [expr {$nkeys - $moved}] [R 0 dbsize]   ;# the histograms are recounted after it
            R 0 debug keysizes-hist-assert 0
            assert_equal 0 [count_log_message 0 "crashed by signal"]
            # The dump is the fork instant: every key, the migrated slots included.
            set dump [file join [lindex [R 0 config get dir] 1] [lindex [R 0 config get dbfilename] 1]]
            set out [exec src/redis-check-rdb $dump]
            assert {[regexp {(\d+) keys read} $out -> read]}
            assert_equal $nkeys $read
            assert_equal [expr {$nkeys - $moved}] [R 0 dbsize]
        }

        # A save that starts while a trim is under way skips the trimmed slots'
        # keys (classic parity) and holds none of their dicts: the freeze leaves
        # them out, and the active trim deletes from them as plain writes.
        test {Hybrid snapshot harness (cluster mode): a save started during a trim holds none of the trimmed slots} {
            # node 0 owns 0-8191 now; migrate 4096-8191 too, trimmed slowly
            R 0 config set rdb-key-save-delay 0
            R 0 flushall
            R 1 flushall
            set kept_slots [dict create]
            set kept 0
            set n 0
            for {set i 0} {$n < 3000} {incr i} {
                set slot [R 0 cluster keyslot "k:$i"]
                if {$slot >= 8192} continue
                R 0 set "k:$i" v
                incr n
                if {$slot < 4096} { dict set kept_slots $slot 1; incr kept }
            }
            R 0 debug asm-trim-method active 5000   ;# 5 ms per trimmed key
            R 1 cluster migration import 4096 8191
            wait_for_condition 1000 10 {
                [CI 0 cluster_slot_migration_active_tasks] == 0 &&
                [CI 0 cluster_slot_migration_active_trim_running] == 1 &&
                [status [Rn 0] rdb_bgsave_in_progress] == 0 && [status [Rn 0] hybrid_snapshot_save_in_progress] == 0
            } else { fail "the trim did not start" }
            R 0 config set rdb-key-save-delay 1000
            R 0 bgsave
            wait_for_condition 100 50 {[status [Rn 0] hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            assert_equal 1 [CI 0 cluster_slot_migration_active_trim_running]   ;# the trim was under way at the freeze
            assert_equal [dict size $kept_slots] [status [Rn 0] hybrid_snapshot_save_dicts_total]
            R 0 config set rdb-key-save-delay 0
            wait_for_condition 300 100 {
                [status [Rn 0] rdb_bgsave_in_progress] == 0 && [status [Rn 0] hybrid_snapshot_save_in_progress] == 0
            } else { fail "hybrid snapshot did not finish" }
            assert_equal ok [status [Rn 0] rdb_last_bgsave_status]
            wait_for_log_messages 0 [list "*BGSAVE done, $kept keys saved, \[1-9\]* keys skipped*"] 0 100 50
            set dump [file join [lindex [R 0 config get dir] 1] [lindex [R 0 config get dbfilename] 1]]
            set out [exec src/redis-check-rdb $dump]
            assert {[regexp {(\d+) keys read} $out -> read]}
            assert_equal $kept $read
            R 0 debug asm-trim-method default
            wait_for_condition 1000 10 {[CI 0 cluster_slot_migration_active_trim_running] == 0} else { fail "the trim did not finish" }
            assert_equal $kept [R 0 dbsize]
            assert_equal 0 [count_log_message 0 "crashed by signal"]
        }
    }
} snap_all_slots_to_node0

# A replica's TRIMSLOTS meets a hybrid save on the replica: the trim waits
# for the save there too. A replica cancels the pending trim jobs it would
# start itself (its master sends TRIMSLOTS); a deferred one is already started
# and must survive that.
start_cluster 2 1 {tags {"snapshot cluster external:skip"} overrides {hybrid-snapshot yes save "" repl-diskless-sync no cluster-node-timeout 60000}} {
    if {[snap_hybrid_supported]} {
        test {Hybrid snapshot harness (cluster mode): a replica's TRIMSLOTS during a save on the replica waits for the save to pass the slots} {
            set nkeys 3000
            for {set i 0} {$i < $nkeys} {incr i} { R 0 set "key:$i" v }
            wait_for_ofs_sync [Rn 0] [Rn 2]
            assert_equal $nkeys [snap_raw_keys 2]
            R 2 config set rdb-key-save-delay 2000   ;# about 6 s for 3000 keys
            R 2 bgsave
            wait_for_condition 100 50 {[status [Rn 2] hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save on the replica not started" }
            R 2 debug keysizes-hist-assert 1
            R 1 cluster migration import 8192 16383
            wait_for_asm_done
            set moved [R 1 dbsize]
            assert {$moved > 0 && $moved < $nkeys}
            wait_for_condition 100 50 {[snap_raw_keys 0] == $nkeys - $moved} else { fail "the source did not trim" }
            wait_for_log_messages -2 {"*Background trim for slots 8192-16383 waits for a hybrid save that still reads them*"} 0 100 50
            # still deferred across the replica's beforeSleep (pending jobs are cancelled there)
            after 300
            assert_equal 1 [CI 2 cluster_slot_migration_bg_trim_save_wait]
            assert_equal 1 [status [Rn 2] hybrid_snapshot_save_in_progress]
            assert_equal $nkeys [snap_raw_keys 2]
            R 2 config set rdb-key-save-delay 0
            wait_for_condition 300 100 {
                [status [Rn 2] rdb_bgsave_in_progress] == 0 && [status [Rn 2] hybrid_snapshot_save_in_progress] == 0
            } else { fail "hybrid snapshot on the replica did not finish" }
            assert_equal ok [status [Rn 2] rdb_last_bgsave_status]
            wait_for_condition 100 50 {
                [CI 2 cluster_slot_migration_bg_trim_save_wait] == 0 && [snap_raw_keys 2] == $nkeys - $moved
            } else { fail "the replica's deferred trim did not run" }
            R 2 debug keysizes-hist-assert 0
            set dump [file join [lindex [R 2 config get dir] 1] [lindex [R 2 config get dbfilename] 1]]
            set out [exec src/redis-check-rdb $dump]
            assert {[regexp {(\d+) keys read} $out -> read]}
            assert_equal $nkeys $read
            assert_equal 0 [count_log_message -2 "crashed by signal"]
        }
    }
} snap_all_slots_to_node0

# The source's slot snapshot for atomic slot migration is a hybrid save over
# the migrating slots: randomized writers race it (emit-ahead, stamps, new keys,
# deletes) and the incremental stream replays them on the destination after
# the snapshot. Meanwhile a hybrid BGSAVE on the destination meets the keys the
# migration creates there, born during that save: its dump holds none of them.
start_cluster 2 0 {tags {"snapshot cluster external:skip"} overrides {hybrid-snapshot yes save "" repl-diskless-sync no cluster-node-timeout 60000}} {
    if {[snap_hybrid_supported]} {
        test {Hybrid snapshot harness (cluster mode): writers race the source's slot snapshot of an atomic slot migration, the destination ends equal; a save on the destination skips the imported keys} {
            foreach n {0 1} {
                R $n config set cluster-slot-migration-handoff-max-lag-bytes 10mb
                R $n config set cluster-slot-migration-write-pause-timeout 60000
            }
            snap_populate_race 0 0
            # two slots the dataset leaves empty: the destination owns one, with
            # keys of its own; the source keeps the other and stays a master
            # (a node left without slots becomes a replica, its full sync a save)
            set empty {}
            for {set i 0} {[llength $empty] < 2} {incr i} {
                set slot [R 0 cluster keyslot "{dst$i}"]
                if {$slot > 0 && $slot < 16383 && [R 0 cluster countkeysinslot $slot] == 0 && [lsearch $empty $slot] < 0} {
                    lappend empty $slot
                    set tag "{dst$i}"
                }
            }
            set own [R 0 cluster keyslot $tag]
            lassign [lsort -integer $empty] lo hi
            set ranges [list 0 [expr {$lo - 1}] [expr {$lo + 1}] [expr {$hi - 1}] [expr {$hi + 1}] 16383]
            if {$lo + 1 > $hi - 1} { set ranges [list 0 [expr {$lo - 1}] [expr {$hi + 1}] 16383] }
            R 1 CLUSTER MIGRATION IMPORT $own $own
            wait_for_asm_done
            for {set i 0} {$i < 2000} {incr i} { R 1 set $tag:$i v }
            # the destination's own save: slow, it runs past the migration
            R 1 config set rdb-key-save-delay 1000000   ;# the walker stays on its first key
            R 1 bgsave
            wait_for_condition 100 50 {[status [Rn 1] hybrid_snapshot_save_in_progress] == 1} else { fail "destination save not started" }
            R 0 debug asm-failpoint migrate-main-channel handoff-prep   ;# writes stop before the handoff
            R 0 config set rdb-key-save-delay 2000   ;# about 7 s for the snapshot: every write below races it
            set task_id [R 1 CLUSTER MIGRATION IMPORT {*}$ranges]
            wait_for_condition 200 10 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "the slot snapshot did not take the hybrid path" }
            for {set n 0} {$n < 400} {incr n} { snap_random_op 0 0 }
            set emitted [hybsnap_stat hybrid_snapshot_save_main_keys]
            # the counters above were read during the snapshot
            if {![s hybrid_snapshot_save_in_progress]} { fail "the slot snapshot ended under the writes: [R 0 CLUSTER MIGRATION STATUS ID $task_id]" }
            assert_morethan $emitted 0
            R 0 config set rdb-key-save-delay 0
            wait_for_condition 1000 10 {
                [regexp {state send-stream} [R 0 CLUSTER MIGRATION STATUS ID $task_id]] && [s hybrid_snapshot_save_in_progress] == 0
            } else { fail "the migration did not reach the streaming phase: [R 0 CLUSTER MIGRATION STATUS ID $task_id]" }
            # DEBUG DIGEST counts an expired key until it is deleted: expire the
            # short-PX keys (snap_random_op) lazily on each side before its digest
            after 500
            for {set i 0} {$i < 80} {incr i} { catch {R 0 exists exp:$i} }
            set ref [R 0 debug digest]
            set refkeys [snap_key_digests 0]
            R 0 debug asm-failpoint "" ""
            wait_for_asm_done
            assert_equal 1 [status [Rn 1] hybrid_snapshot_save_in_progress]   ;# the import landed under it
            for {set i 0} {$i < 2000} {incr i} { R 1 del $tag:$i }
            for {set i 0} {$i < 80} {incr i} { catch {R 1 exists exp:$i} }
            if {[R 1 debug digest] ne $ref} { snap_fail_with_diff $refkeys [snap_key_digests -1] "destination differs from the source" }
            assert_morethan [R 1 dbsize] 3000
            R 1 config set rdb-key-save-delay 0
            wait_for_condition 300 100 {
                [status [Rn 1] rdb_bgsave_in_progress] == 0 && [status [Rn 1] hybrid_snapshot_save_in_progress] == 0
            } else { fail "destination save did not finish" }
            assert_equal ok [status [Rn 1] rdb_last_bgsave_status]
            set dump [file join [lindex [R 1 config get dir] 1] [lindex [R 1 config get dbfilename] 1]]
            set out [exec src/redis-check-rdb $dump]
            assert {[regexp {(\d+) keys read} $out -> read]}
            assert_equal 2000 $read   ;# its fork instant: its own keys, none imported
        }
    }
} snap_all_slots_to_node0

# SFLUSH (experimental, not built by default) meets a hybrid save: its slots
# are still served, so it cannot wait for the save; it runs as an active trim,
# deleting through the save key by key, and a background trim never moves a
# dict the save holds.
start_cluster 1 0 {tags {"snapshot cluster external:skip experimental"} overrides {hybrid-snapshot yes save "" repl-diskless-sync no}} {
    if {[snap_hybrid_supported]} {
        test {Hybrid snapshot harness (cluster mode): SFLUSH of slots a save holds runs as an active trim; the dump holds them} {
            set nkeys 3000
            set kept 0
            for {set i 0} {$i < $nkeys} {incr i} {
                R 0 set "key:$i" v
                if {[R 0 cluster keyslot "key:$i"] < 8192} { incr kept }
            }
            R 0 config set rdb-key-save-delay 2000   ;# about 6 s for 3000 keys
            R 0 bgsave
            wait_for_condition 100 50 {[status [Rn 0] hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
            R 0 debug keysizes-hist-assert 1
            # The scan goes up the slots: 8192-16383 is the part it reaches last.
            set rd [redis_deferring_client]
            $rd sflush 8192 16383   ;# blocking: replies when the trim completes
            wait_for_log_messages 0 {"*Active trim scheduled for slots: 8192-16383*"} 0 100 50
            assert_equal {{8192 16383}} [$rd read]
            $rd close
            assert_equal 1 [status [Rn 0] hybrid_snapshot_save_in_progress]   ;# the flush ended under the save
            assert {[status [Rn 0] hybrid_snapshot_save_dicts_done] < [status [Rn 0] hybrid_snapshot_save_dicts_total]}
            assert_equal 0 [count_log_message 0 "Background trim started"]
            assert_equal $kept [R 0 dbsize]
            assert_equal $kept [snap_raw_keys 0]
            R 0 config set rdb-key-save-delay 0
            wait_for_condition 300 100 {
                [status [Rn 0] rdb_bgsave_in_progress] == 0 && [status [Rn 0] hybrid_snapshot_save_in_progress] == 0
            } else { fail "hybrid snapshot did not finish" }
            assert_equal ok [status [Rn 0] rdb_last_bgsave_status]
            R 0 debug keysizes-hist-assert 0
            # The dump is the fork instant: every key, the flushed slots included.
            set dump [file join [lindex [R 0 config get dir] 1] [lindex [R 0 config get dbfilename] 1]]
            set out [exec src/redis-check-rdb $dump]
            assert {[regexp {(\d+) keys read} $out -> read]}
            assert_equal $nkeys $read
            # Without a save holding them, SFLUSH is a background trim again
            # (of some of the slots: all of them is a plain flush, no trim).
            R 0 set "{high}k" v
            assert {[R 0 cluster keyslot "{high}k"] >= 8192}
            assert_equal {{8192 16383}} [R 0 sflush 8192 16383]
            wait_for_log_messages 0 {"*Background trim started for slots: 8192-16383*"} 0 100 50
            assert_equal $kept [R 0 dbsize]
            assert_equal 0 [count_log_message 0 "crashed by signal"]
        }
    }
}

# ---------------------------------------------------------------------------
# Arena fork visibility: classic fork children (AOF rewrite, diskless
# sync, module fork) map the hybrid arena while they run, the hybrid child
# never does, and hybrid-snapshot can be switched off at runtime.
# ---------------------------------------------------------------------------
set ::snap_fork_module [file normalize tests/modules/fork.so]

proc snap_wait_forkable {want} {
    if {![snap_arena_available]} return
    wait_for_condition 100 20 {[s hybrid_snapshot_arena_forkable] == $want} else {
        fail "arena forkable flag did not become $want"
    }
}

# ---- Diskless full sync through the hybrid child ----------------

proc snap_sync_dataset {} {
    r flushall
    set rd [redis_deferring_client]
    for {set i 0} {$i < 20000} {incr i} { $rd set k:$i [string repeat v 40] }
    for {set i 0} {$i < 20000} {incr i} { $rd read }
    for {set h 0} {$h < 200} {incr h} {
        set args {}
        for {set j 0} {$j < 64} {incr j} { lappend args f$j [string repeat w 96] }
        $rd hset bh:$h {*}$args
    }
    for {set h 0} {$h < 200} {incr h} { $rd read }
    $rd close
    assert_equal hashtable [r object encoding bh:0]
    r set big [string repeat x 200000]
}

proc snap_wait_link_up {{level 0}} {
    wait_for_condition 500 100 {[s $level master_link_status] eq {up}} else { fail "replication not established" }
}

foreach rdb_channel {yes no} {
    start_server {tags {"snapshot diskless external:skip"} overrides {hybrid-snapshot yes save "" appendonly no repl-diskless-sync yes repl-diskless-sync-delay 0 repl-timeout 10}} {
        r config set repl-rdb-channel $rdb_channel
        set master [srv 0 client]
        set master_host [srv 0 host]
        set master_port [srv 0 port]
        set shape [expr {$rdb_channel eq "yes" ? "replica socket" : "parent process pipe"}]

        test "Hybrid diskless sync (rdb-channel $rdb_channel): converges under write load, one full sync, hybrid path" {
            snap_sync_dataset
            set saves0 [s hybrid_snapshot_saves]
            set load1 [start_write_load $master_host $master_port 20]
            set load2 [start_write_load $master_host $master_port 20]
            after 200
            start_server {overrides {save ""}} {
                r replicaof $master_host $master_port
                snap_wait_link_up
                after 500
                stop_write_load $load1
                stop_write_load $load2
                wait_for_ofs_sync $master [srv 0 client]
                assert_equal [$master dbsize] [r dbsize]
                assert_equal [$master debug digest] [r debug digest]
                assert_equal [expr {$saves0 + 1}] [s -1 hybrid_snapshot_saves]
                assert_equal 1 [s -1 sync_full]
                assert {[count_log_message -1 "Background RDB transfer started by pid"] >= 1}
                assert {[count_log_message -1 "to $shape (hybrid"] >= 1}
                assert_equal 0 [s -1 rdb_bgsave_in_progress]
                # PSYNC continues from the snapshot offset: no second full sync
                after 500
                assert_equal 1 [s -1 sync_full]
                assert_equal up [s master_link_status]
                r replicaof no one
            }
        }

        test "Hybrid diskless sync (rdb-channel $rdb_channel): a replica's own running hybrid save is aborted by the full-sync load" {
            snap_sync_dataset
            start_server {overrides {save "" hybrid-snapshot yes}} {
                populate 3000 old: 40
                r config set rdb-key-save-delay 2000
                r bgsave
                wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started on the replica" }
                r replicaof $master_host $master_port
                snap_wait_link_up
                # the load emptied every db: the save was stopped first, as the classic save kills its child
                assert_equal 0 [s hybrid_snapshot_save_in_progress]
                assert {[count_log_message 0 "Hybrid snapshot: scan aborted"] >= 1}
                wait_for_ofs_sync $master [srv 0 client]
                assert_equal [$master dbsize] [r dbsize]
                assert_equal [$master debug digest] [r debug digest]
                assert_equal 0 [r exists old:1]
                r config set rdb-key-save-delay 0
                r replicaof no one
            }
        }

        test "Hybrid diskless sync (rdb-channel $rdb_channel): two replicas share one child" {
            snap_sync_dataset
            set saves0 [s hybrid_snapshot_saves]
            $master config set repl-diskless-sync-delay 2
            start_server {overrides {save ""}} {
                start_server {overrides {save ""}} {
                    [srv 0 client] replicaof $master_host $master_port
                    [srv -1 client] replicaof $master_host $master_port
                    snap_wait_link_up 0
                    snap_wait_link_up -1
                    wait_for_ofs_sync $master [srv 0 client]
                    wait_for_ofs_sync $master [srv -1 client]
                    assert_equal [$master debug digest] [[srv 0 client] debug digest]
                    assert_equal [$master debug digest] [[srv -1 client] debug digest]
                    assert_equal [expr {$saves0 + 1}] [s -2 hybrid_snapshot_saves]
                    assert_equal 2 [s -2 connected_slaves]
                    [srv 0 client] replicaof no one
                    [srv -1 client] replicaof no one
                }
            }
            $master config set repl-diskless-sync-delay 0
        }

        test "Hybrid diskless sync (rdb-channel $rdb_channel): replica disconnect mid-transfer, the next sync works" {
            snap_sync_dataset
            set saves0 [s hybrid_snapshot_saves]
            $master config set rdb-key-save-delay 200
            start_server {overrides {save ""}} {
                r replicaof $master_host $master_port
                wait_for_condition 100 50 {[s -1 hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid transfer did not start" }
                # drop the replica's connections while the child is streaming
                $master client kill type replica
                wait_for_condition 200 100 {[s -1 rdb_bgsave_in_progress] == 0} else { fail "transfer did not end after the disconnect" }
                assert_equal PONG [$master ping]
                $master config set rdb-key-save-delay 0
                snap_wait_link_up
                wait_for_ofs_sync $master [srv 0 client]
                assert_equal [$master debug digest] [r debug digest]
                assert {[s -1 hybrid_snapshot_saves] >= $saves0 + 2}
                r replicaof no one
            }
        }

        if {$rdb_channel eq "yes"} {
            test "Hybrid diskless sync (rdb-channel yes): a replica that stops reading never blocks the master" {
                snap_sync_dataset
                # a bigger stream so the socket fills while the replica is stopped
                set rd [redis_deferring_client]
                for {set i 0} {$i < 100000} {incr i} { $rd set fill:$i [string repeat z 200] }
                for {set i 0} {$i < 100000} {incr i} { $rd read }
                $rd close
                $master config set rdb-key-save-delay 20
                $master config set repl-timeout 3
                start_server {overrides {save ""}} {
                    set replica_pid [srv 0 pid]
                    r replicaof $master_host $master_port
                    wait_for_condition 100 50 {[s -1 hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid transfer did not start" }
                    exec kill -STOP $replica_pid
                    # the master keeps serving while its child waits on the socket
                    set pings 0
                    for {set n 0} {$n < 20} {incr n} {
                        after 100
                        if {[$master ping] eq "PONG"} { incr pings }
                    }
                    # the transfer ends by repl-timeout (or the retained limit), never by a hung main thread
                    set ended [catch {wait_for_condition 300 100 {[s -1 rdb_bgsave_in_progress] == 0} else { error "still in progress after 30 s" }} err]
                    exec kill -CONT $replica_pid
                    $master config set rdb-key-save-delay 0
                    $master config set repl-timeout 10
                    assert_equal 20 $pings
                    if {$ended} { fail "transfer did not end while the replica was stopped: $err" }
                    assert_equal 0 [s -1 hybrid_snapshot_save_in_progress]
                    # the replica resyncs once it runs again
                    snap_wait_link_up
                    wait_for_ofs_sync $master [srv 0 client]
                    assert_equal [$master debug digest] [r debug digest]
                    r replicaof no one
                }
            }
        }
    }
}

# ---- Module contract: REDISMODULE_OPTIONS_HANDLE_HYBRID_SNAPSHOT ----

set ::snap_violate_module [file normalize tests/modules/hybridviolate.so]

start_server {tags {"snapshot modules external:skip"} overrides {hybrid-snapshot yes save "" appendonly no}} {
    test {Hybrid snapshot modules: the bundled modules do not block the hybrid path} {
        assert_equal {} [s hybrid_snapshot_blocked_by]
    }

    test {Hybrid snapshot modules: a module with a data type and no opt-in is named and sends saves to the fork child} {
        set loglines [count_log_lines 0]
        r module load $::snap_violate_module
        assert_equal hybridviolate [s hybrid_snapshot_blocked_by]
        wait_for_log_messages 0 {"*has save callbacks but did not declare REDISMODULE_OPTIONS_HANDLE_HYBRID_SNAPSHOT*"} $loglines 50 10
        r flushall
        r hv.set hv:1 hello
        r set hv:probe 1
        populate 2000 k: 40
        set saves0 [s hybrid_snapshot_saves]
        set loglines [count_log_lines 0]
        r bgsave
        waitForBgsave r
        assert_equal ok [s rdb_last_bgsave_status]
        assert_equal $saves0 [s hybrid_snapshot_saves]
        wait_for_log_messages 0 {"*falling back to the fork child, module 'hybridviolate'*"} $loglines 50 10
        # the classic child has the keyspace: the callback's probes succeeded there
        wait_for_log_messages 0 {"*hv_save: OpenKey=key Call=reply*"} $loglines 50 10
        if {[snap_arena_available]} { snap_wait_forkable 0 }
        r debug reload nosave
        assert_equal hello [r hv.get hv:1]
    }

    test {Hybrid snapshot modules: once opted in the hybrid path runs and the child refuses keyspace calls} {
        r hv.optin 1
        assert_equal {} [s hybrid_snapshot_blocked_by]
        set saves0 [s hybrid_snapshot_saves]
        set loglines [count_log_lines 0]
        r bgsave
        snap_wait_bgsave_done
        assert_equal ok [s rdb_last_bgsave_status]
        assert_equal [expr {$saves0 + 1}] [s hybrid_snapshot_saves]
        wait_for_log_messages 0 {"*called RedisModule_OpenKey inside the hybrid snapshot child*"} $loglines 50 10
        wait_for_log_messages 0 {"*called RedisModule_Call inside the hybrid snapshot child*"} $loglines 50 10
        wait_for_log_messages 0 {"*hv_save: OpenKey=NULL Call=NULL*"} $loglines 50 10
        r debug reload nosave
        assert_equal hello [r hv.get hv:1]
        assert_equal 2002 [r dbsize]
    }

    test {Hybrid snapshot modules: withdrawing the opt-in blocks the hybrid path again} {
        r hv.optin 0
        assert_equal hybridviolate [s hybrid_snapshot_blocked_by]
        r hv.optin 1
        assert_equal {} [s hybrid_snapshot_blocked_by]
    }

    test {Hybrid snapshot modules: RM_SetLRU and RM_SetLFU on a READ handle write in place during a save} {
        r flushall
        r set plain v
        populate 3000 k: 40
        set digest [debug_digest]
        r config set rdb-key-save-delay 2000
        r bgsave
        snap_wait_save_started
        # [SetLRU read, SetLRU write, SetLFU read, SetLFU write] under the LRU
        # policy: both handles succeed while the key is pending save; the LRU
        # is written in place, the save still completes and the data matches
        r config set maxmemory-policy allkeys-lru
        assert_equal {1 1 0 0} [r hv.setlru plain]
        assert {[r object idletime plain] >= 1}
        r config set maxmemory-policy allkeys-lfu
        assert_equal {0 0 1 1} [r hv.setlru plain]
        r config set maxmemory-policy noeviction
        r config set rdb-key-save-delay 0
        snap_wait_bgsave_done
        assert_equal ok [s rdb_last_bgsave_status]
        r debug reload nosave
        assert_equal $digest [debug_digest]
    }
}

start_server {tags {"snapshot fallback external:skip"} overrides {hybrid-snapshot yes save "" appendonly no repl-diskless-sync yes repl-diskless-sync-delay 0}} {
    r module load $::snap_fork_module

    proc snap_fallback_dataset {} {
        r flushall
        populate 3000 k: 40
        r hset h f1 v1 f2 v2
        r sadd s a b c
        r rpush l 1 2 3
        r zadd z 1 a 2 b
        r set big [string repeat x 20000]
    }

    test {Arena fork visibility: INFO exposes it and it is DONTFORK while the feature is on} {
        assert_match {*hybrid_snapshot_arena_forkable:*} [r info memory]
        if {[snap_arena_available]} { assert_equal 0 [s hybrid_snapshot_arena_forkable] }
    }

    test {BGREWRITEAOF with hybrid-snapshot on and the RDB preamble: the hybrid scan writes the base file, the arena stays DONTFORK, the AOF reloads} {
        snap_fallback_dataset
        set digest [debug_digest]
        set saves0 [s hybrid_snapshot_saves]
        r config set rdb-key-save-delay 300
        r config set appendonly yes   ;# starts the rewrite
        wait_for_condition 100 20 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid rewrite not started" }
        if {[snap_arena_available]} { assert_equal 0 [s hybrid_snapshot_arena_forkable] }
        r config set rdb-key-save-delay 0
        waitForBgrewriteaof r
        assert_equal ok [s aof_last_bgrewrite_status]
        assert_equal [expr {$saves0 + 1}] [s hybrid_snapshot_saves]
        r debug loadaof
        assert_equal $digest [debug_digest]
        r config set appendonly no
    }

    test {BGREWRITEAOF through the hybrid killed by 'appendonly no': the save is released, the next BGSAVE works} {
        snap_fallback_dataset
        set digest [debug_digest]
        r config set rdb-key-save-delay 300
        r config set appendonly yes   ;# starts the hybrid rewrite
        wait_for_condition 100 20 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid rewrite not started" }
        r config set appendonly no    ;# killAppendOnlyChild: no done handler runs on this path
        assert_equal 0 [s hybrid_snapshot_save_in_progress]
        assert_equal 0 [s aof_rewrite_in_progress]
        r config set rdb-key-save-delay 0
        r bgsave
        snap_wait_bgsave_done
        assert_equal ok [s rdb_last_bgsave_status]
        r debug reload nosave
        assert_equal $digest [debug_digest]
    }

    test {FLUSHALL during a hybrid BGREWRITEAOF lets the rewrite finish on the detached dbs; the AOF then loads empty} {
        snap_fallback_dataset
        set saves0 [s hybrid_snapshot_saves]
        r config set rdb-key-save-delay 300
        r config set appendonly yes   ;# starts the hybrid rewrite
        wait_for_condition 100 20 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid rewrite not started" }
        r flushall
        assert_equal 0 [r dbsize]
        assert_equal 1 [s hybrid_snapshot_save_in_progress]   ;# the rewrite goes on with the fork-instant dbs
        r config set rdb-key-save-delay 0
        waitForBgrewriteaof r
        assert_equal ok [s aof_last_bgrewrite_status]
        assert_equal [expr {$saves0 + 1}] [s hybrid_snapshot_saves]
        r set after:flush 1
        r debug loadaof   ;# base (fork instant) + incr (FLUSHALL, SET)
        assert_equal 1 [r dbsize]
        assert_equal 1 [r get after:flush]
        r config set appendonly no
    }

    test {BGREWRITEAOF with hybrid-snapshot on and no preamble: the hybrid scan writes the command-form base file, the arena stays DONTFORK, the AOF reloads} {
        r config set aof-use-rdb-preamble no
        snap_fallback_dataset
        set digest [debug_digest]
        set saves0 [s hybrid_snapshot_saves]
        r config set rdb-key-save-delay 300
        r config set appendonly yes   ;# starts the rewrite
        snap_wait_save_started
        if {[snap_arena_available]} { assert_equal 0 [s hybrid_snapshot_arena_forkable] }
        r config set rdb-key-save-delay 0
        waitForBgrewriteaof r
        assert_equal ok [s aof_last_bgrewrite_status]
        assert_equal [expr {$saves0 + 1}] [s hybrid_snapshot_saves]
        assert {[count_log_message 0 "streams the AOF base file"] >= 1}
        r debug loadaof
        assert_equal $digest [debug_digest]
        r config set appendonly no
        r config set aof-use-rdb-preamble yes
    }

    test {Diskless full sync with hybrid-snapshot on: the hybrid child streams the replica, the arena is never mapped} {
        snap_fallback_dataset
        set digest [debug_digest]
        set saves0 [s hybrid_snapshot_saves]
        start_server {overrides {hybrid-snapshot yes}} {
            r replicaof [srv -1 host] [srv -1 port]
            wait_for_condition 100 100 {
                [s master_link_status] eq {up}
            } else { fail "replication not established" }
            wait_for_condition 50 100 {
                [r dbsize] == [[srv -1 client] dbsize]
            } else { fail "replica did not receive all keys" }
            assert_equal $digest [debug_digest]
            assert_equal [expr {$saves0 + 1}] [s -1 hybrid_snapshot_saves]
            assert {[count_log_message -1 "Background RDB transfer started by pid"] >= 1}
            if {[snap_arena_available]} { assert_equal 0 [s -1 hybrid_snapshot_arena_forkable] }
            r replicaof no one
        }
    }

    test {Module fork with hybrid-snapshot on: the child runs and exits with its code} {
        r fork.create 3 100000
        wait_for_condition 20 100 {
            [r fork.exitcode] != -1
        } else { fail "fork didn't terminate" }
        assert_equal 3 [r fork.exitcode]
        snap_wait_forkable 0
    }

    test {Module fork with REDISMODULE_FORK_NO_KEYSPACE: the arena stays DONTFORK for the child's whole life, its keyspace calls are refused} {
        snap_fallback_dataset
        set digest [debug_digest]
        set loglines [count_log_lines 0]
        set flips [count_log_message 0 "Hybrid arena made forkable for a MODULE child"]
        r fork.nokeyspace k:1 1500000   ;# probes the keyspace APIs on an existing key, then lives 1.5 s
        wait_for_log_messages 0 {"*nokeyspace child started*"} $loglines 50 100
        if {[snap_arena_available]} {
            # sampled through the child's life: never flipped for it
            for {set i 0} {$i < 10} {incr i} {
                assert_equal 0 [s hybrid_snapshot_arena_forkable]
                after 50
            }
        }
        # writes while it runs land in the live keyspace as usual
        r set during:nokeyspace 1
        wait_for_condition 100 100 {[r fork.exitcode] != -1} else { fail "module fork did not exit" }
        assert_equal 0 [r fork.exitcode]
        wait_for_log_messages 0 {"*called RedisModule_OpenKey inside a module fork child created with REDISMODULE_FORK_NO_KEYSPACE*"} $loglines 50 10
        assert_equal $flips [count_log_message 0 "Hybrid arena made forkable for a MODULE child"]
        snap_wait_forkable 0
        r del during:nokeyspace
        assert_equal $digest [debug_digest]
    }

    test {Mutual exclusion: a hybrid save keeps the arena DONTFORK, a rewrite asked meanwhile is scheduled and runs after} {
        snap_fallback_dataset
        r config set rdb-key-save-delay 1000
        r bgsave
        snap_wait_save_started
        assert_match {*scheduled*} [r bgrewriteaof]
        assert_equal 1 [s aof_rewrite_scheduled]
        if {[snap_arena_available]} { assert_equal 0 [s hybrid_snapshot_arena_forkable] }
        r config set rdb-key-save-delay 0
        snap_wait_bgsave_done
        assert_equal ok [s rdb_last_bgsave_status]
        wait_for_condition 200 50 {
            [s aof_rewrite_scheduled] == 0 && [s aof_rewrite_in_progress] == 0
        } else { fail "scheduled rewrite did not run" }
        assert_equal ok [s aof_last_bgrewrite_status]
        snap_wait_forkable 0
    }

    test {Mutual exclusion: BGSAVE during a fallback child is scheduled, the arena stays forkable until that child exits} {
        snap_fallback_dataset
        r fork.create 0 1500000   ;# a module fork is a classic (fallback) child: the arena is made forkable for it; it exits after 1.5 s
        if {[snap_arena_available]} {
            wait_for_condition 100 20 {[s hybrid_snapshot_arena_forkable] == 1} else { fail "arena not forkable for the module child" }
        }
        set saves [s hybrid_snapshot_saves]
        assert_match {*scheduled*} [r bgsave schedule]
        assert_equal 0 [s hybrid_snapshot_save_in_progress]
        if {[snap_arena_available]} { assert_equal 1 [s hybrid_snapshot_arena_forkable] }
        wait_for_condition 100 100 {[r fork.exitcode] != -1} else { fail "module fork did not exit" }
        wait_for_condition 200 50 {
            [s hybrid_snapshot_saves] == $saves + 1 && [s rdb_bgsave_in_progress] == 0 && [s hybrid_snapshot_save_in_progress] == 0
        } else { fail "scheduled save did not run" }
        assert_equal ok [s rdb_last_bgsave_status]   ;# hybrid_snapshot_saves moved: the scheduled save took the hybrid path
        snap_wait_forkable 0
    }

    test {CONFIG SET hybrid-snapshot is refused while a save runs} {
        r config set rdb-key-save-delay 1000
        r bgsave
        snap_wait_save_started
        assert_error {*cannot change*} {r config set hybrid-snapshot no}
        assert_equal yes [lindex [r config get hybrid-snapshot] 1]
        r config set rdb-key-save-delay 0
        snap_wait_bgsave_done
    }

    test {CONFIG SET hybrid-snapshot no rolled back by a bad parameter leaves the feature on} {
        assert_error {*maxmemory-policy*} {r config set hybrid-snapshot no maxmemory-policy nosuchpolicy}
        assert_equal yes [lindex [r config get hybrid-snapshot] 1]
        snap_wait_forkable 0
    }

    test {Runtime switch: off takes the classic save path with a forkable arena; on again needs a restart} {
        start_server {overrides {hybrid-snapshot yes save ""}} {
            snap_fallback_dataset
            set digest [debug_digest]
            r config set hybrid-snapshot no
            snap_wait_forkable 1
            r bgsave
            waitForBgsave r
            assert_equal ok [s rdb_last_bgsave_status]
            assert_equal 0 [s hybrid_snapshot_saves]               ;# classic path, not a hybrid save
            r debug reload
            assert_equal $digest [debug_digest]
            # On is a startup choice.
            assert_error {*only at startup*} {r config set hybrid-snapshot yes}
            assert_equal no [lindex [r config get hybrid-snapshot] 1]
            populate 500 off: 40                        ;# allocated outside the arena while off
            set digest2 [debug_digest]
            r bgsave
            waitForBgsave r
            assert_equal 0 [s hybrid_snapshot_saves]
            r debug reload                              ;# saves: the restart below loads this dataset
            assert_equal $digest2 [debug_digest]
            restart_server 0 true false
            assert_equal yes [lindex [r config get hybrid-snapshot] 1]
            snap_wait_forkable 0
            assert_equal $digest2 [debug_digest]
            r bgsave
            snap_wait_bgsave_done
            assert_equal ok [s rdb_last_bgsave_status]
            assert_equal 1 [s hybrid_snapshot_saves]
            r debug reload nosave
            assert_equal $digest2 [debug_digest]
            snap_assert_placement_clean
        }
    }

    test {Runtime switch: off while the server is loading takes effect} {
        start_server {overrides {hybrid-snapshot yes save ""}} {
            populate 20000 ld: 40
            set digest [debug_digest]
            r save
            r config set key-load-delay 200
            r config set loading-process-events-interval-bytes 1024
            set rd [redis_deferring_client]
            $rd debug reload nosave
            wait_for_condition 100 20 {[s loading] eq 1} else { fail "the load did not start" }
            r config set hybrid-snapshot no
            snap_wait_forkable 1
            assert_equal 1 [s loading]                  ;# switched while keys were still being loaded
            r config set key-load-delay 0
            assert_equal OK [$rd read]
            $rd close
            assert_equal $digest [debug_digest]
            assert_error {*only at startup*} {r config set hybrid-snapshot yes}
            r bgsave
            waitForBgsave r
            assert_equal 0 [s hybrid_snapshot_saves]    ;# classic path
            r debug reload nosave
            assert_equal $digest [debug_digest]
        }
    }

    test {Runtime switch: started off, the arena is forkable and on is refused} {
        start_server {overrides {hybrid-snapshot no save ""}} {
            if {[snap_arena_available]} { assert_equal 1 [s hybrid_snapshot_arena_forkable] }
            assert_error {*only at startup*} {r config set hybrid-snapshot yes}
            assert_equal no [lindex [r config get hybrid-snapshot] 1]
            populate 100 k: 40
            set d [debug_digest]
            r bgsave
            waitForBgsave r
            assert_equal 0 [s hybrid_snapshot_saves]
            r debug reload
            assert_equal $d [debug_digest]
        }
    }

    r module unload fork
}
