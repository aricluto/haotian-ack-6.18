# mi_reclaim - ported to ACK 6.18.39 (compile/ABI-verified only)

Status: **built, 0 unresolved symbols, vermagic 6.18.39-4k-gbcaa716397f8; not device-tested.**
`mi_reclaim.ko` (409616 bytes, `depends=xr_qi`, parm `refill_cpus` perm 0644),
built against `out-gki-bringup-618`.

Base: `vendor-modules-src/dada-closed-modules/ported/mi_reclaim/mi_reclaim.c`
(6.6 port, 27/30 functions byte-identical to stock). Rewritten for 6.18:

## Three gates
1. **ABI**: `mi_reclaim` imports only `is_qos_task` and `kern_qi_set_qos` from
   `xr_qi`; `out-oot-618/xr_qi/Module.symvers` is identical to
   `mihw-618/xr_qi/Module.symvers` (diff empty) and prototypes match
   `mihw-618/xr_qi/xr_qi.h`. Per-task flags moved from 6.6
   `task_struct + 0xdd8` to `android_vendor_data1[62]` (walt uses slots 0..54,
   `walt_task_struct` = 440 bytes; perf_helper reserves slot 63), compile-time
   `static_assert` present.
2. **6.18 semantics**:
   - Bypass pages are frozen: `__alloc_pages_noprof()` calls
     `__alloc_frozen_pages_noprof()` (hook at `mm/page_alloc.c:5269`) and then
     `set_page_refcounted()`. `mi_alloc_pages_reclaim_bypass()` now calls
     `set_page_count(page, 0)` on a page taken from the pool, matching
     `mi_mempool`'s 6.18 fix. Pool pages are allocated with refcount 1 and
     freed with `__free_pages(page, 0)` in cleanup (valid, count 1 -> 0).
   - Stock GFP literal `0x112dc2` decoded = `GFP_HIGHUSER | __GFP_ZERO |
     __GFP_NOWARN | __GFP_NORETRY` (same bit layout in 6.6/6.18).
   - `NR_KERNEL_MISC_RECLAIMABLE` is enum index 34 in both 6.6 and 6.18; used by
     name.
   - `try_to_free_mem_cgroup_pages()` gained `int *swappiness` (5th arg); pass
     `NULL` (safe, as in kernel callers). `MEMCG_RECLAIM_MAY_SWAP = 2`.
   - All raw `gstat(0xNN)` internal offsets replaced by named `atomic64_t`/
     `atomic_t` fields; no hardcoded struct offsets.
   - Cleanup: deinit removes sysfs group before `kobject_put`, error paths stop
     the worker safely, `list_del_init` on pool pages.
3. **Stock disasm**: verified `pool_add_page` / `pool_remove_page` (node stat
   `NR_KERNEL_MISC_RECLAIMABLE`, zone_idx < 1 rejected), `refill_worker_fn` (pool
   fill loop, 512-page slices, `kern_qi_set_qos(0x26)`, `refill_high_mark`
   80%/50% marks), `mi_alloc_pages_reclaim_bypass` (stock 2-bit GFP zone table
   `0x250015`, `ZONE_MOVABLE` mapped to 4, DMA32 bail-out), `mi_tune_scan_type`
   / `mi_throttle_direct_reclaim_bypass` / wmark boost math, sysfs command set,
   module params/metadata.

## Static scan notes
Expected intentional kernel page APIs: `set_page_count(pg, 0)` (frozen-page
handoff, line 1100), `__alloc_pages` (pool refill/prefill, lines 486/678),
`__free_pages` (pool cleanup, line 232). Hex literals are non-offset constants:
QOS value `0x26`, sysfs masks `0x1f/0x7f/0xff`, flag documentation strings, and
stock `alloc_flags & 0x238` reserve mask. No `panic(`, `BUG_ON(`,
`__copy_from_user`, `__copy_to_user`, `put_page`, `SP_EL0`.
