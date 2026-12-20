# MITEe 6.18 reconstruction

Reconstruction of the current stock `mitee_dlkm.ko` (OS4.0.4.0):

- stock md5: `15fdc6eae6de40b08ed85ad0be78c390`
- stock sha256: `da931dc3a2238da1cfbf1716dd3e1043c51d6ac8828648bad8f4866e2b4d55be`
- target kernel: `6.18.39-4k-gef7b4112e6fb`

## Current status

Implemented as one module (`obj-m := mitee_dlkm.o`) from 24 translation units:

- `mitee_core.c` — tee_core driver ops, sessions, invoke/cancel, tee rpc
- `mitee_smc_notify.c` — SMC notify init/connect/signal/data
- `mitee_msg_queue.c`, `mitee_msgq_ops.c`, `mitee_msgq_control.c`,
  `mitee_msgq_receiver.c`, `mitee_msgq_platform.c`, `mitee_msgq_owner.c`,
  `mitee_msgq_device.c` — message queue, transport, control, owner/device
- `mitee_shm.c` — shared-memory pool/frame/ring
- `mitee_memory.c` — memory registry, register/unregister, reclaim, RPC memory
- `mitee_yield.c` — yield admission and exchange
- `mitee_rpc.c`, `mitee_params.c`, `mitee_rpc_i2c.c` — RPC dispatch, params, i2c
- `mitee_tasks.c` — worker/task lifecycle
- `mitee_supp.c` — supplicant device, request/recv/send, shm alloc/free
- `mitee_tui.c`, `mitee_tui_shm.c` — TUI device, ioctl, shm pool
- `mitee_client.c` — client device, ioctl, buffer resolve/release, ops/desc
- `mitee_secure_mem.c` — `mitee_secure_memory_callback`
- `mitee_tee_ops.c` — `mitee_tee_buffer_ops`, `mitee_tee_yield_ops`
- `mitee_tee_shm_compat.c` — 6.18 local `mitee_tee_shm_get_fd` compat
- `mitee_probe.c` — platform driver probe/shutdown/notify/init_module

The reconstructed module exposes the same three GPL exports as stock:

- `mitee_smc_notify_connect`
- `mitee_smc_notify_signal`
- `mitee_smc_notify_data`

## Build

```sh
export PATH=/home/aric/h17/neoteric/prebuilts/clang/host/linux-x86/clang-r596125/bin:$PATH
export CCACHE_DIR=/home/aric/h17/gki-7.3/ccache
make -C /home/aric/h17/gki-7.3/kernel-6.18 \
  O=/home/aric/h17/gki-7.3/out-gki-bringup-618 \
  ARCH=arm64 LLVM=1 LLVM_IAS=1 CC="ccache clang" \
  KBUILD_MODPOST_WARN=1 \
  M=/home/aric/h17/gki-7.3/out-mitee-ida/recon modules
```

Result: `KERNEL_RC=0`, zero unresolved, no compile warnings/errors.

Artifact:

- `mitee_dlkm.ko`
- sha256: `51067f7d4fed38a3bde91472a363242fa19c1c9c20c0979f13793f0ca8982f36`
- md5: `d2eb3092ea1cf8aa70146450b1596993`

## Host tests

All 12 host tests are under `hosttest/` with fake Linux headers:

- `test_protocol` — SMC notify, msgq pack/unpack/control/replies/transport, shm
- `test_memory` — memory track/untrack/get/reclaim/register/alloc_owned
- `test_yield` — yield call/exchange
- `test_rpc` — RPC waitqueue/callback/dispatch/invoke/shm alloc/free
- `test_tasks` — tasks init/start/worker/call/abort/stop
- `test_supp` — supp init/request/recv/send/shm/device/ioctl
- `test_tui` — TUI shm/device/client/request/rpc/ioctl/mmap
- `test_params` — from_params/params_put/`mitee_rpc_i2c`
- `test_secure_mem` — `mitee_secure_memory_callback` alloc/lend/release paths
- `test_core` — tee_core session/invoke/cancel/call/rpc
- `test_client` — client open/release/ioctl/buffer/session/invoke/cancel
- `test_probe` — platform probe rollback/success and driver registration (30/30)

All tests pass after rebuilding from current sources.

## Strict comparison notes

See [`../STRICT_COMPARE.md`](../STRICT_COMPARE.md). Summary:

- stock FUNC: 180; new FUNC: 183
- missing: `_copy_from_user`, `_copy_to_user` (6.18 inline copies instead)
- extra: `_inline_copy_from_user`, `_inline_copy_to_user`,
  `mitee_shm_fop_mmap`, `mitee_shm_fop_release`, `mitee_tee_shm_get_fd`
- imports are 6.18 API/compiler replacements (noprof allocation APIs,
  `find_vma`, `tee_shm_register_kernel_buf`, local `tee_shm` fd compat, etc.)
- module description/license/name/alias/vermagic align; `depends` order differs
- structure sizes differ by 6.18 `struct mutex`/lock layout; field order and
  semantics follow stock BTF

## Device loading checklist

Not loaded as part of reconstruction; no device operations were executed here.
Before any `insmod` on a live device:

1. Match `uname -r` with module vermagic `6.18.39-4k-gef7b4112e6fb`.
2. Check whether stock `mitee_dlkm` / `tee` / `gh_*` / `qcom-scm` /
   `secure_buffer` modules are loaded; do not hot-replace an active stock
   driver.
3. Ensure dependency symbols are already present (`insmod` does not fetch
   dependencies like `modprobe`).
4. Capture `dmesg` before/after and verify probe, `/dev/tee*`, platform driver
   binding.
5. Note: the module matches stock in having `init_module` only and no
   `cleanup_module`; once loaded, a reboot is required to unload it.
