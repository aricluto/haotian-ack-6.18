# haotian-ack-6.18 (WIP)

Xiaomi 15 Pro (`haotian` / SM8750) — Android Common Kernel **6.18.39** bring-up.

> **Status: WIP** — Daily-bootable core with `sched-walt`, full `mihw-618` Xiaomi/QTI scheduling/perf/memory stack (34 module dirs incl. `vip_sched`, `rtg`, `mi_game`, `perfmgr`, `sched-penalty`, `mi_mempool`, `unfairmem`, `mi_reclaim`, `perf_helper`, `thermal_pause`, `lz4asm`, `mi_mtmr`, `xr_qi`/`xr_qs`, `millet_*`, `mpam*`, `dcvs_scmi`), **BBRv3** TCP congestion control, `msm_video` hardware encode/decode (incl. HDR HEVC & 4K AV1 60fps), `rmnet_shs`/`rmnet_ctl`/`rmnet_core`, TEE/Weaver/lockscreen, Face Unlock SHM (`mifaced`), camera (all 4 sensors incl. 5x tele + EVA/CVP preview), audio/mic, vibration, Wi-Fi, 5G mobile data, Bluetooth, NFC tap, GLINK/ADSP, and root working.
> Latest tested build: `6.18.39-4k-gddf25a1c7237` (slot `_a`, Android 15 / OS4.0.4.0 vendor, KernelSU root, `sched_proxy_exec=0`, **532** staged / **531** loaded `.ko` modules: `vendor_ramdisk=311`, `system_dlkm=102`, `vendor_dlkm=119`, `0` Oops/panic/BUG/`Bad page state`).

## Branches

| Branch | Purpose |
| --- | --- |
| `kernel-6.18` | GKI 6.18 core kernel (default branch, synced at `ac7a8c27e` + README) |
| `sm8750-modules` | Out-of-tree Qualcomm / Xiaomi kernel modules (synced at `e223e54`) |
| `meta` | Build/pack scripts, configs, `walt-618/`, `mihw-618/`, and authoritative `mitee_dlkm` (`out-mitee-ida/recon/`, synced at `087b37b`) |

## Working / Fixed

- **Boot & Stability**: Boots cleanly to Android with **532** staged / **531** loaded modules (`5` coresight excluded); `Oops: 0`, `Kernel panic: 0`, `Bad page state: 0`, `soft lockup: 0`, `vip replace: 0`, `double dequeue: 0`, real `BUG: 0`. Fixed ACK 6.18 `CONFIG_SCHED_PROXY_EXEC=y` hard-freeze deadlock by passing **`sched_proxy_exec=0`** in `vendor_cmdline` (`meta` `087b37b`), `of_iommu` NULL crash, and MiTEE stack-protector panic.
- **Scheduler (`sched-walt`)**: Ported to ACK 6.18 (`task_struct.android_vendor_data1` expanded to 64 `u64`s in `8727a54c5`, `walt-618/` on `meta` `52f3b36`..`758845d`); `policy0`/`policy6` both run `walt` governor. Fixed `sched_delayed` ordering & `WALT-BUG` accounting / `BUG_ON` removals (`60d941d`, `1a1dd18`, `758845d`), aligned `fstat`/`pkg_load`/`metis_choose_cpu_args`/`plat_mi_set_next_freq`/`plat_game_should_skip_migrate` against stock `sched-walt.ko` (`e95f2df`), and disabled `CONFIG_SCHED_PROXY_EXEC` at runtime (`sched_proxy_exec=0`) to avoid AB-BA deadlocks with Xiaomi/WALT/QOS hooks.
- **Xiaomi / QTI `mihw-618/` Stack** (`meta` `2386220`..`087b37b`, kernel exports/SCMI/hooks `a6756c627`, `dc57b412c`):
  - **34 module directories** ported and auto-loaded cleanly (`vendor_ramdisk` + `vendor_dlkm`): `plat_common`, `perf_actuator`, `mist`, `rtg`, `vip_sched`, `xr_qi`, `xr_qs`, `mpam*` (`cpu_mpam`, `platform_mpam`, `slc_mpam`, `mpam_msc*` — all 5 devices bound), `dcvs_scmi` (`qti_dmof_scmi`, `dynpf_scmi`, `cpufreq_stats_scmi_v2/v3`), `cdsprm`, `mem_hooks`/`mem-offline`, `mi_mempool`, `mi_wmark`, `dynamic_readahead`, `scene_swappiness`, `mi_dcvs_arbi`, `sched-penalty`, `perfmgr`, `mi_wq_dynamic_priority`, `millet_*` + `binder_gki`, `mi_game`, plus newly ported `unfairmem`, `mi_reclaim`, `perf_helper`, `thermal_pause`, `lz4asm`, and `mi_mtmr` (`1e6e9cb`, `902ce8d`).
  - **Key 6.18 fixes verified**:
    - `rtg` / `walt_related_thread_group` 16 B heap OOB (`88 B` in `kmalloc-96` vs `104 B`) and `vip_sched` `sched_delayed` / `rq->curr` lifecycle under `PROXY_EXEC` (`1a1dd18`, `94400b0`).
    - `mi_mempool` returning frozen pages (`set_page_count(page, 0)`) cleared `nonzero _refcount` (`94400b0`); initializing `CONFIG_MM_ID` fields (`folio->_mm_ids = 0`, `_mm_id_mapcount[0/1] = -1`) in `prep_compound_head()` cleared `BUG: Bad page state: nonzero mm mapcount 0` (`087b37b`).
    - `perfmgr` fixes: ioctl/gpu show, policy refcount leak, `MIN_FREQ` clamp, remap `kstrdup` leak, and `scaling_c` ns/us cooldown mismatch (`62eafb9`, `50f3543`, `51bd770`).
    - `mist` fixes: prevent `u32` overflow at 4.32 GHz and clamp `min_stall` (`d6c3b54`).
    - `lz4_decompress_bypass` & `del_page_from_lrulist` vendor trace hooks added (`dc57b412c`) for `lz4asm` and `mi_mtmr`.
    - `xr_qi` `binder_thread.task` offset (`0x1b8` → `0x1d8`) and `is_async`/`is_reply` flags updated for 6.18 (`2b2a936`).
    - `qcom_scmi_vendor` passes `rx_size=0` to `xfer_get_init()` (`a6756c627`), fixing `-ERANGE` on 6.18 mailbox SCMI (`SCMI_SHMEM_MAX_PAYLOAD_SIZE=104`) and unblocking `mpam*` and `qti_dmof_scmi`.
    - `millet_monitor` auto-starts cleanly with all 3 epoll sockets registered (no restart loop).
    - `qcom_stats` DT match added for `qcom,rpmh-stats-v4` (`a6756c627`).
- **Hardware Video (`msm_video`)**: Ported `sun/iris35` (`ae5d0f9`, `ac1dd5c` metadata `q->lock` fix); `/dev/video32` & `/dev/video33` bound to `aa00000.qcom,vidc`.
  - **Encode**: `screenrecord --size 1280x720` (31KB MP4 via VPU35, zero `vb2_queue_init` errors).
  - **Decode**: Verified in `tv.danmaku.bili` — **HDR HEVC 60fps** (`c2.qti.hevc.decoder`, `DISPLAY_P3` / `Dynamice_range HDR`, `12763/12752` frames clean close) and **4K AV1 60fps** (`c2.qti.av1.decoder`, SDR), both `Render:300(Avg:16ms), Drop:0`, `+0` steady-state missed frames, zero `iommu`/`kgsl`/`vb2` errors.
- **Root**: KernelSU rebuilt against `6.18.39-4k-g2688f79f5bda` (`init_boot-ksu-auto.img`, `181/181` CRC match, `250/250` vmlinux symbols, `u:r:ksu:s0`).
- **Wi-Fi**: `qca_cld3_peach_v2`, `wlan0` 5 GHz connected (`btpower` shared `sw_ctrl` pinctrl fix); `cnss2` retries transient QMI `-EAGAIN` (`-11`) on WLFW requests (`481ccf4`), eliminating intermittent FW-ready timeout at boot.
- **Networking (`BBRv3`)**: Imported BBRv3 from `google/bbr` via `op13_kernel_6.18` (`ac7a8c27e`); kernel default remains `cubic` and runtime tuning switches `tcp_congestion_control` to `bbr`.
- **Charging (`qti_battery_charger`)**: Remapped ADSP `USB_ADAP_TYPE 9` to `APPLE_BRICK_ID` (shifted to `11` on 6.18, `82a474c4b`).
- **Mobile Data & `rmnet_shs`**: `selinux_policycap_netlink_xperm()` returns `false` to match stock 6.6 (`dd1c9be05`); `rmnet_ctl`, `rmnet_core`, `rmnet_shs` (`initializing rmnet_data1`), `rmnet_aps`, `rmnet_offload`, `rmnet_perf`, `rmnet_perf_tether`, `rmnet_wlan` all auto-load cleanly; `dataipa` `gsi.c` skips `complete()` on unallocated ch/ev (`4ac793e`) and returns error instead of `GSI_ASSERT()` on channel start timeout (`e223e54`).
- **Runtime Memory & Swap Tuning**: Persisted via KSU (`thp=[madvise]` clearing default `[always]` 313 MB `AnonHugePages` → `0 kB`, MGLRU `lru_gen=0x0003` / `min_ttl_ms=3000`, `kswapd_vm_swappiness=100`, `tcp_congestion_control=bbr`, daily `perfmgr_enable=0`).
- **Bluetooth**: `/dev/ttyHS0` & `/dev/ttyHS5` restored (`88c5ade30` + `meta` `d75dd90`); `bt_fm_swr` auto-loads cleanly with matching CRCs; auto-connects at boot (`STATE_CONNECTED` / `OPEN(3)`).
- **GLINK / ADSP Stability**: `qcom_glink_smem_register()` calls `qcom_glink_native_start()` (`862eb272c`) and advertises `GLINK_FEATURE_ZERO_COPY` (`b30ff7815`); `rpmsg_ctrl.0.0` present on `adsp`, `cdsp`, and `mss`.
- **TEE / Weaver / Lockscreen**: Reconstructed `mitee_dlkm` (`out-mitee-ida/recon/`, hardened in `meta` `8987942` + `b65f6f6`), `/dev/tee0` & `/dev/teepriv0`, `tee-supplicant` alive, `vendor.mitee_vm.boot_completed=1`, `rpmb_state=1`, `weaver read OK`, Gatekeeper synthetic password verification OK, PIN lockscreen unlock confirmed.
- **Face Unlock (`mifaced`) SHM**: Fixed dynamic `vmalloc` SHM tail-page `mmap` rounding (`meta` `e7b6897` + `433660f`); `load face_ta, ret: success`, `init_share_buffer` succeeds, `enumerateEnrollments`/`getAuthenticatorId` OK, zero `0xFFFF000C` / `0xffff0006` errors (enrollment/unlock UI re-test pending).
- **Camera & EVA/CVP**: All 4 sensors (`ovx9100` wide, `ov32b40` front, `s5kjn1` ultra, `imx858` 5x tele) + `sem1217s` OIS probe cleanly via dynamic TLMM GPIO remapping in `cam_res_mgr` (`d9b22db`); `msm-eva.ko` ported (`639bcbe`, `meta` `b558672`) and fixed `of_iommu_get_resv_regions()` (`4a0620740`) so `/dev/cvp` initializes cleanly (`EVA.FIRMWARE.4.1-23`), DMM/WARP sessions start, and `StreamOn` runs with zero `CreateEVASession` / `SIGABRT` errors.
- **Audio & Mic**: `sun-mtp-snd-card` registered (`card_state=1`), `cs35l43` DSP firmware loaded & calibrated, `cs40l26-codec.2.auto` bound; speaker, earpiece, and mic confirmed working.
- **Vibration**: Fixed by sound card bring-up (`card_state=1`); `feedback 1` and `prebaked 0` complete with `upload_ret=0`, `TRIGGER_CP`, `COMPLETE_MBOX`, `erase_ret=0`.
- **Light Sensor (`TCS3720`)**: Front ALS (`0x33`, 342 events), Raw Data (`0x83f`), and Strm (`0x42f`) live in `sensorservice` (`Cct Sensor` `0x759` has no active subscriber unless opened by e.g. CIT 29).
- **NFC**: `stm_nfc_i2c` & `stm_st54se_gpio` loaded, `/dev/st21nfc` & `st54spi_gpio` present, `nfc.initialized=true`, `Nfc is enabled`; live card tap verified (`tag_dispatch` notification posted, IRQ 319 fired `1217` times, zero `-107` errors during/after tap; `bad ioctl 59914` confirmed present on stock `stm_nfc_i2c.ko`, not a 6.18 regression).
- **Satellite Modem (`soc:tiantong_mdm`)**: Closed as non-bug — `2410DPN6CC` (non-satellite SKU) has no WL2868C PMIC on `1-002f`; `wl2868c_regulator_probe()` NACKs 3x and intentionally returns `0`.
- **Log & PM Noise Cleanup**: `qrtr/ns.c` continues `DEL_CLIENT` broadcast past `-ENOSPC` and ratelimits/details failing `node:port` (identified `1:16487` svc 60); `mi_disp` backlight updates moved to `DEBUG`; `cnss2` skips DRV fast-suspend when `CONFIG_MHI_BUS_MISC` is absent (stops 1 Hz `-95` thrash); `gsi` stop-retry downgraded to `GSIDBG`.

## Remaining Bugs & Next Plan

| Priority | Area | Status / Notes |
| --- | --- | --- |
| Low | **ADSP `SNS_SEE_L_*` I2C timeout** | Intermittent `sns_com_port_i2c.c:257: I2C_ERROR_TRANSFER_TIMEOUT` (4 crashes in `0..502s`, then 0 crashes over ~15 min incl. 3 min Dozing with `LPI +4`). Ruled out `adsp_sleepmon`, `proxy_consumer`, missing modules, and AP TLMM pinmux. Next A/B if it recurs: KSU overlay `enable_island=0` in `sm8750_power_0.json`. |
| Low | **WALT non-fatal `WALT-BUG` counters** | Occasional `pds > pds_sum` (early boot) and `src_crs/src_prs < task_contrib` warnings remain print-only (`walt_debug_initial_values()`). |
| Low | **`mihw-618` follow-up checks** | Extended soak on full 532-module build + `mi_mempool` `CONFIG_MM_ID` fix, `perfmgr` in-game test (`perfmgr_enable=0` daily), `dynpf_scmi` / `cpufreq_stats_scmi_v2` userspace interface check, and `millet_monitor` `getopt` AVC. |
| Low | **ZRAM compression** | `zram0` currently defaults to `[lzo-rle]`; test switching to `lz4` (with `lz4asm`) + `recomp_algorithm=zstd`. |
| Planned | **`proxy_exec` compatibility** | Currently disabled via `sched_proxy_exec=0` in `vendor_cmdline` (`meta` `087b37b`); audit `CONFIG_SCHED_PROXY_EXEC=n` kernel option vs fixing Xiaomi/WALT/QOS hook locking. |
| Low | **Unverified peripherals** | Camera full CIT/video/photo re-test (incl. 5x tele), face unlock UI enrollment/recognition, headphone jack, OTG, wireless/reverse charging, DP output, magnetic hall sensor. |

## Build Guide

> The scripts in `meta` currently contain default paths from the original dev environment — adjust `ROOT` / `CLANG_BIN` / stock-backup paths (or pass the CLI flags shown below) to match your machine.

### 1. Workspace & Prerequisites

```bash
mkdir -p <workspace> && cd <workspace>
git clone -b meta https://github.com/aricluto/haotian-ack-6.18.git .
git clone -b kernel-6.18 https://github.com/aricluto/haotian-ack-6.18.git kernel-6.18
git clone -b sm8750-modules https://github.com/aricluto/haotian-ack-6.18.git sm8750-modules
```

You will need:
- **Toolchain**: Android Clang/LLVM toolchain (`clang`, `lld`, `llvm-strip`; optional `ccache`).
- **Host tools**: `python3`, `unpack_bootimg`, `mkbootimg`, `avbtool`, `mkfs.erofs`, `lz4`, `cpio`.
- **Stock inputs from your device / matching firmware**:
  - Stock 6.6 `modules.load` lists (`vendor_ramdisk`, `system_dlkm`, `vendor_dlkm`) as the `--golden` reference.
  - Stock `boot_a.img` and `vendor_boot_a.img` backups (used as header, DTB, bootconfig, and non-module ramdisk skeletons).

### 2. Build Core Kernel & In-Tree Modules

Commit changes first so `vermagic` stays clean (no `-dirty` suffix):

```bash
export PATH=<clang-bin>:$PATH
make -C kernel-6.18 O=../out-gki-bringup-618 \
  ARCH=arm64 LLVM=1 LLVM_IAS=1 -j$(nproc) Image modules
```

Keep both `.config` and `.config.gki-defconfig-base` in `out-gki-bringup-618/` for the module staging step.

### 3. Build Out-of-Tree Modules

```bash
# Build all OOT subsystems in dependency order (stages into out-oot-618/)
bash scripts/build-oot-618.sh

# Or rebuild selected keys (order matters: audio_core before bt; rmnet_mem/dataipa before rmnet_core)
bash scripts/build-oot-618.sh walt video rmnet_mem dataipa rmnet_core
```

### 4. Generate Module Staging & Dependency Tables

```bash
python3 scripts/gen-modules-load-618.py --golden <stock-golden-modules-dir>
```

Checks for dependency cycles, missing `.ko` files, and `vermagic` mismatches across `vendor_ramdisk`, `system_dlkm`, and `vendor_dlkm`.

### 5. Optional: Root (`kernelsu.ko`)

Build your KernelSU fork (`CONFIG_KSU=m`, `CONFIG_KSU_TRACEPOINT_HOOK=y`) out-of-tree against `out-gki-bringup-618`, strip debug info (`llvm-strip -d`), verify `__versions` CRCs match `out-gki-bringup-618/Module.symvers`, and pack it into `init_boot-ksu-auto.img`.

### 6. Pack & Verify Images

```bash
python3 scripts/pack-images-618.py --verify
```

Outputs `boot.img`, `vendor_boot.img`, `system_dlkm.img`, and `vendor_dlkm.img` under `out-images-618/`. `--verify` performs an offline round-trip check (unpack, SHA256, AVB footer, cpio contents, `modules.load`, erofs, and SELinux xattrs).

## Flashing Notes

- Always flash the full 5 `_a` partitions together (`boot_a`, `vendor_boot_a`, `init_boot_a`, `system_dlkm_a`, `vendor_dlkm_a`).
- **Do not** reboot into `fastbootd` from 6.18 physical partitions — flash stock `boot_a`/`vendor_boot_a` in bootloader first to enter stock `fastbootd` for logical partitions.
