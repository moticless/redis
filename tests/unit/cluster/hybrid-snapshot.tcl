# Hybrid snapshot in cluster mode (RDB form). The child writes the size hints
# once per db: a dump saved under writes, where records of many slots reach
# the child mixed, has the size of an idle one and of the classic one.
start_cluster 1 0 {tags {external:skip cluster snapshot} overrides {hybrid-snapshot yes save ""}} {
    proc hybsnap_cluster_dump_size {} {
        wait_for_condition 300 100 {
            [s rdb_bgsave_in_progress] == 0 && [s hybrid_snapshot_save_in_progress] == 0
        } else { fail "save did not finish" }
        assert_equal ok [s rdb_last_bgsave_status]
        file size [file join [lindex [r config get dir] 1] [lindex [r config get dbfilename] 1]]
    }

    # Every key again, with the value it has: the dataset does not change.
    proc hybsnap_cluster_write_all {nkeys nbig} {
        set rd [redis_deferring_client]
        for {set i 0} {$i < $nkeys} {incr i} { $rd set key:$i [string repeat x 64] }
        for {set i 0} {$i < $nbig} {incr i} { $rd set big:$i [string repeat y 5000] }
        for {set i 0} {$i < $nkeys + $nbig} {incr i} { $rd read }
        $rd close
    }

    test {Hybrid snapshot in cluster mode: SLOT_INFO once per slot whatever order the records arrive in} {
        set nkeys 20000
        set nbig 500   ;# above hybrid-snapshot-nofork-max-bytes: saved by the child
        hybsnap_cluster_write_all $nkeys $nbig
        set ref [debug_digest]
        set saves0 [s hybrid_snapshot_saves]

        r bgsave
        set idle [hybsnap_cluster_dump_size]
        assert_equal [expr {$saves0 + 1}] [s hybrid_snapshot_saves]

        # 20500 keys x 100 us: about 2 s, in which every key is written.
        r config set rdb-key-save-delay 100
        r bgsave
        wait_for_condition 50 50 {[s hybrid_snapshot_save_in_progress] == 1} else { fail "hybrid save not started" }
        hybsnap_cluster_write_all $nkeys $nbig
        assert_equal 1 [s hybrid_snapshot_save_in_progress]
        set emitted [hybsnap_stat hybrid_snapshot_save_main_keys]
        assert {$emitted > $nkeys / 2}   ;# most keys reached the child from the main thread, slots mixed
        r config set rdb-key-save-delay 0
        set busy [hybsnap_cluster_dump_size]
        assert_equal [expr {$saves0 + 2}] [s hybrid_snapshot_saves]

        # A repeated SLOT_INFO is 4 to 5 bytes; the slack is for the aux fields.
        assert {abs($busy - $idle) <= 16}
        r debug reload nosave
        assert_equal $ref [debug_digest]

        r config set hybrid-snapshot no   ;# until restart: the classic child
        r bgsave
        set classic [hybsnap_cluster_dump_size]
        assert_equal [expr {$saves0 + 2}] [s hybrid_snapshot_saves]
        assert {abs($busy - $classic) <= 16}
        if {$::verbose} { puts "cluster dump sizes: idle $idle, under writes $busy ($emitted keys emitted by the main thread), classic $classic" }
    }
}
