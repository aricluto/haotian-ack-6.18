# thermal_pause - ported to ACK 6.18.39 (compile/ABI-verified only)

Status: **built, 0 unresolved symbols, vermagic 6.18.39-4k-gbcaa716397f8; not device-tested.**
`thermal_pause.ko` (296760 bytes, `depends=sched-walt`), built against
`out-gki-bringup-618`.

Source: vendor `drivers/thermal/qcom/thermal_pause.c` (matches stock strings
and 7.3 prebuilt behavior, including cancel_work_sync cleanup fixes).

## Three gates
1. **ABI**: depends on `sched-walt`; imports `walt_pause_cpus` and
   `walt_resume_cpus` (CRC from `out-oot-618/walt/Module.symvers`, identical to
   `walt-618/Module.symvers`). Calls use `PAUSE_THERMAL` = 0x02 from
   `walt-618/include/linux/sched/walt.h`; stock disassembly passes `w1 = 2` at
   both calls. Preserves exports `thermal_pause_notifier_register`,
   `thermal_pause_notifier_unregister`, `thermal_paused_cpumask` (GPL, same
   names/signatures as stock).
2. **6.18 semantics**: 6.18 `platform_driver.remove` is `void
   (*)(struct platform_device *)` (was `int`), adapted; added explicit
   `<linux/platform_device.h>` include; `cpuhp_remove_state_nocalls()` is
   inline to exported `__cpuhp_remove_state`; `devm_kzalloc` -> exported
   `devm_kmalloc`; 6.18 `of_get_next_available_child()` drops previous node ref
   internally; `cancel_work_sync()` sequencing (7.3 source) drains both work
   types before unlinking list entries; mutex dropped around
   `walt_pause_cpus/resume_cpus` calls as stock does.
3. **Stock disasm**: verified probe (of child nodes, `qcom,cpus` phandle ->
   CPU mask, `qcom,cdev-alias` fallback `thermal-pause-%lX`, thermal cooling
   device registration), cooling ops max/current state, cpuhp
   `CPUHP_AP_ONLINE_DYN` setup, pause/resume mutex unlock/relock around walt
   calls, notifier chain events 1/0 per CPU, paused cpumask update, exported
   symbols. `MODULE_DESCRIPTION` added (stock modinfo had none) to satisfy 6.18
   modpost.

## Static safety scan
No `panic(`, `BUG_ON(`, `__copy_from_user`, `__copy_to_user`, `set_page_count`,
`put_page`, `alloc_pages`, `__free_pages`, `SP_EL0`, or hex literals.
