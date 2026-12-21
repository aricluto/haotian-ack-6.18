# unfairmem - ported to ACK 6.18.39 (compile/ABI-verified only)

Status: **built, 0 unresolved symbols, vermagic 6.18.39-4k-gbcaa716397f8; not device-tested.**
`unfairmem.ko` (224176 bytes, `depends=`), built against `out-gki-bringup-618`
with `ARCH=arm64 LLVM=1 LLVM_IAS=1`.

## Three gates
1. **ABI**: no cross-module structs. Stock 6.6 reads `SP_EL0 + 0x618` (1560) for
   the compared PID and `SP_EL0 + 0x620` (1568) for the stack canary; 1560 is
   `task_struct->pid` (right before `stack_canary`). `pahole` on
   `out-gki-bringup-618/vmlinux`: `pid` 1880, `tgid` 1884, `stack_canary` 1888.
   Port uses `current->pid`, no hardcoded offsets.
2. **6.18 semantics**: hooks `android_vh_get_page_wmark` and
   `android_vh_shrink_slab_bypass` signatures match 6.18 `trace/hooks/mm.h` /
   `vmscan.h`. `proc_ops` uses 6.18 field names. Exit unregisters both hooks and
   removes `/proc/mi_mem_engine/{scene_tid,sf_pid}` and the directory (stock
   leaked the proc entries).
3. **Stock disasm**: verified `mi_get_page_wmark_boost` (flag 1/2 and contiguous
   non-zero PID prefix; subtract `wmark >> (flag==1 ? 2 : 3)`, else add
   `wmark >> 3`), `try_shrink_skip`, `mimem_scene_write/show`, `sf_pid` write/show,
   and the 0664 proc modes. 7.3 prebuilt behavior differs from 6.6 stock on one
   point (7.3 restores `msf_pid` into `pid_array[0]` after zeroing, stock 6.6
   zeroes it); this port follows the 7.3 Fix. Malformed multi-int writes return
   `-EINVAL` (stock returned `-ENOSPC`) and reset `boost_flag = 0`.

## Static safety scan
No `panic(`, `BUG_ON(`, `__copy_from_user`, `__copy_to_user`, `set_page_count`,
`put_page`, `alloc_pages`, `__free_pages`; `SP_EL0`/`0x618` only in a comment.
Both writes use bounded 128-byte zeroed stack buffers + `copy_from_user` + NUL.
