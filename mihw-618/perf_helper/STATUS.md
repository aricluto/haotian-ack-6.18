# perf_helper - ported to ACK 6.18.39 (compile/ABI-verified only)

Status: **built, 0 unresolved symbols, vermagic 6.18.39-4k-gbcaa716397f8; not device-tested.**
`perf_helper.ko` (442744 bytes, `depends=sched-walt`), built against
`out-gki-bringup-618`.

Sources: `reversed/perf_helper.c`, `reversed/perf_helper.strings.txt`, stock
disassembly `stock-modules/perf_helper.ko` (the reversed C omitted
`perflock_records_write`, `mimdlog_write`, `android_vh_tune_scan_type`, which
were reconstructed from disassembly).

## Three gates
1. **ABI** (pahole on `vmlinux` and `out-oot-618/walt/sched-walt.ko`):
   - `task_struct`: flags 84, prio 168, se 192 (size 320), pid 1880, tgid 1884,
     comm 2392, group_leader 1944, signal 2464, sched_task_group 1080,
     `android_vendor_data1[64]` 3392 (512 B), `android_oem_data1[6]` 3904.
   - `walt_task_struct` size 440 (slots 0..54); perf_helper timestamp uses
     `android_vendor_data1[63]`, mi_reclaim flags use slot 62; compile-time
     asserts enforce no overlap. `walt_rq.skip_mvp` is at offset 600 matching
     6.6, but `walt_rq` is not exported by sched-walt (`Module.symvers`), so the
     tick_entry write of `skip_mvp` is omitted (no undefined symbol).
   - `rq`: nr_running 8, cfs 512, curr 3664, cpu 3952, cfs_tasks 3960.
     `cfs_rq`: h_nr_runnable 24, sum_w_vruntime 32, sum_weight 40,
     zero_vruntime 48, curr 72.
   - depends=sched-walt via exported `walt_sched_clock` (same value as
     sched_clock() unless WALT clock suspended).
2. **6.18 semantics**: `__get_task_comm` -> `get_task_comm()` macro;
   `kmalloc_trace` -> `kmalloc()`; `fortify_panic` -> compiler-emitted
   `__fortify_panic`; `raw_read_lock(tasklist_lock)` -> `read_lock()`;
   cgroup legacy cftypes use 6.18 `read_u64` and
   `write(struct kernfs_open_file *, ...)`, removed with `cgroup_rm_cftypes()`;
   sysfs kobjects parented to `&THIS_MODULE->mkobj.kobj` (stock used
   `__this_module + 0x68` = module kobj); static const proc_ops (no dangling
   compound literals); stack buffers always NUL-terminated.
   Restricted `android_rvh_*` probes cannot be unregistered in 6.18 (stock also
   did not unregister): **do not rmmod after insmod**.
3. **Stock disasm**: verified procfs rings (2048 x 144-byte perflock records
   with head/tail wrap; 128 x 1048-byte exception entries with count+1; 2048 x
   144-byte mimdlog), kswapd/kcompactd/surfaceflinger/RenderEngine PID scans,
   kdamond write format `<cpu,cpu,...>;<pid>` and show string, mimd trigger queue
   (max 11, pop-on-read), notifier, global reclaim worker (target div/mod
   10^7), tune_scan_type (PF_KSWAPD skip, "mimd"/"g_reclaim_thread"/"sh"
   checks), sched hooks (prio >= 100, !PF_IDLE, on_cpu == 1), tick thresholds
   (default 60000 and `(val >> 5) > 0x752` guard), sysfs modes 0664.

## Static scan notes
`copy_from_user` only (6 bounded uses); no `__copy_from_user`,
`__copy_to_user`, `panic(`, `BUG_ON(`, `set_page_count`, `put_page`,
`alloc_pages`, `__free_pages`, `SP_EL0`. Hex literals are protocol constants
(`0x752` stock guard), not struct offsets.
