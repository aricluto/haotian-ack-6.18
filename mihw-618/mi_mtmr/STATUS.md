# mi_mtmr port status (ACK 6.18.39, haotian / SM8750)

- Source: stock Xiaomi `mi_mtmr` 6.6 module (`stock-modules/mi_mtmr.ko`) ported to
  ACK 6.18.39 using `/home/aric/h17/gki-7.3/out-gki-bringup-618` as build tree.
- Verification level: **compile / ABI / static-scan verified only**.
  **Not tested on device.**
- Build: 0 errors, 0 warnings.
- Vermagic: `6.18.39-4k-gddf25a1c7237` (matches
  `out-gki-bringup-618/include/config/kernel.release`).
- modinfo: `name=mi_mtmr`, `license=GPL`, `depends=xr_qi`,
  `description=A module for multi-thread memory reclamation`.
- Exports preserved:
  - `EXPORT_SYMBOL(mi_mtmr_kobj)`
  - `EXPORT_SYMBOL(kshrinkslabd_stats)` (size `0xa0`, layout matching stock BTF)
  - `EXPORT_SYMBOL_GPL(shrink_nomap)`
  - `EXPORT_SYMBOL_GPL(mi_noncompress_add_folio)`
- All 23 stock vendor hooks are accounted for: 22 registered via
  `register_trace_android_vh_*`, `android_vh_del_page_from_lrulist` invoked
  directly as a traceiter call in CS isolation. `android_vh_mark_page_accessed`
  is renamed to `android_vh_mark_folio_accessed` in 6.18 (and is gated by
  `!lru_gen_enabled()` in 6.18 core, so it is inert with MGLRU always-on).
- All subsystems default to disabled (`*.enable` = 0); tunables match stock
  `.data` defaults (`count=6`, `age_ms=300`, `min_target_ratio=4`,
  `noncompress_ratio=50`, `max_sleep_time=30000`).
- Folio flags: stock bits 32..35 (`PG_readahead_lru`, `PG_noncompress`,
  `PG_nomap`, `PG_morechance`) map to `PG_oem_reserved_1..4`.
  `PG_oem_reserved_5` is left untouched (used by 6.18 core).
  Stock `PG_pin` (bit 36) is not represented as a folio flag; CS keeps
  isolated folios protected via clear `PG_lru` + a `folio_try_get()` reference.
- Safety deviations (intentional):
  - `folio_isolate_lru`/`lru_gen_del_folio`/`update_lru_size` handle MGLRU.
  - CS isolation uses `lru_gen_del_folio()` under `lruvec->lru_lock`; only the
    non-MGLRU branch issues the `android_vh_del_page_from_lrulist` trace call.
  - Custom `lruvec_add/del` hooks handle existing OEM flags even if a sysfs
    enable bit was cleared while folios were still tracked, avoiding private
    LRU-linkage corruption on disable.
  - Timers use `timer_setup()` and `timer_delete_sync()`; CS sysfs zero path
    uses `timer_delete()`.
  - No `page_pinner_inited`/`__page_pinner_put_page` calls from this module;
    6.18 `folio_put` inlines its own page-pinner handling that resolves to
    exported core symbols.
- Pending live verification: boot ≥3 min with real app launches/switches,
  enable each subsystem via live `insmod` + sysfs, verify counters/restores,
  then `rmmod` cleanly; capture dmesg/pstore and count `Oops`, `BUG:`,
  `Bad page state`, `Kernel panic`, etc.
