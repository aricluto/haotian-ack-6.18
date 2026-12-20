# haotian-ack-6.18 (WIP)

Xiaomi 15 Pro (`haotian` / SM8750) — Android Common Kernel **6.18.39** bring-up.

> **Status: WIP** — Daily-bootable core with `sched-walt`, `msm_video` hardware encode/decode (incl. HDR HEVC & 4K AV1 60fps), `rmnet_shs`/`rmnet_ctl`/`rmnet_core`, TEE/Weaver/lockscreen, Face Unlock SHM (`mifaced`), camera (all 4 sensors incl. 5x tele + EVA/CVP preview), audio/mic, vibration, Wi-Fi, 5G mobile data, Bluetooth, NFC tap, GLINK/ADSP, and root working.
> Latest tested build: `6.18.39-4k-g2688f79f5bda` (slot `_a`, Android 15 / OS4.0.4.0 vendor, rebuilt KernelSU root, ~42s boot, `0` OOT CRC mismatches across 101 modules).

## Branches

| Branch | Purpose |
| --- | --- |
| `kernel-6.18` | GKI 6.18 core kernel (default branch, synced at `8727a54c5` + README) |
| `sm8750-modules` | Out-of-tree Qualcomm / Xiaomi kernel modules (synced at `4ac793e`) |
| `meta` | Build/pack scripts, configs, `walt-618/`, and authoritative `mitee_dlkm` (`out-mitee-ida/recon/`, synced at `63dc752`) |

## Working / Fixed

- **Boot & Stability**: Boots cleanly to Android (`sys.boot_completed=1` in ~42s); `of_iommu` NULL crash and MiTEE stack-protector panic fixed. `TOTAL OOT CRC MISMATCHES: 0` across all 101 OOT `.ko` modules (build ordering fixed in `meta` `63dc752`).
- **Scheduler (`sched-walt`)**: Ported to ACK 6.18 (`task_struct.android_vendor_data1` expanded to 64 `u64`s in `8727a54c5`, `walt-618/` on `meta` `52f3b36`..`8998f0b`); `policy0`/`policy6` both run `walt` governor. Fixed `PROXY_EXEC` / `EEVDF` bootloops and 3-pass audit CRITICAL/HIGH findings; `double enqueue/dequeue` reduced from `17,230` to `0`. Residual `ds > cra` root-caused to `core.c:2263`/`fair.c:5685` `sched_delayed` ordering and fixed locally in `meta` `60d941d` (pending next rebuild/flash).
- **Hardware Video (`msm_video`)**: Ported `sun/iris35` (`ae5d0f9`, `ac1dd5c` metadata `q->lock` fix); `/dev/video32` & `/dev/video33` bound to `aa00000.qcom,vidc`.
  - **Encode**: `screenrecord --size 1280x720` (31KB MP4 via VPU35, zero `vb2_queue_init` errors).
  - **Decode**: Verified in `tv.danmaku.bili` — **HDR HEVC 60fps** (`c2.qti.hevc.decoder`, `DISPLAY_P3` / `Dynamice_range HDR`, `12763/12752` frames clean close) and **4K AV1 60fps** (`c2.qti.av1.decoder`, SDR), both `Render:300(Avg:16ms), Drop:0`, `+0` steady-state missed frames, zero `iommu`/`kgsl`/`vb2` errors.
- **Root**: KernelSU rebuilt against `6.18.39-4k-g2688f79f5bda` (`init_boot-ksu-auto.img`, `181/181` CRC match, `250/250` vmlinux symbols, `u:r:ksu:s0`).
- **Wi-Fi**: `qca_cld3_peach_v2`, `wlan0` 5 GHz connected (`btpower` shared `sw_ctrl` pinctrl fix); `cnss2` retries transient QMI `-EAGAIN` (`-11`) on WLFW requests (`481ccf4`), eliminating intermittent FW-ready timeout at boot.
- **Mobile Data & `rmnet_shs`**: `selinux_policycap_netlink_xperm()` returns `false` to match stock 6.6 (`dd1c9be05`); `rmnet_ctl`, `rmnet_core`, `rmnet_shs` (`initializing rmnet_data1`), `rmnet_aps`, `rmnet_offload`, `rmnet_perf`, `rmnet_perf_tether`, `rmnet_wlan` all auto-load cleanly; `dataipa` `gsi.c` skips `complete()` on unallocated ch/ev (`4ac793e`).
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
| Low | **WALT `ds > cra` & `WALT-UG`** | `ds > cra` fixed locally (`meta` `60d941d`, pending rebuild/flash); 1 isolated `WALT-UG src_crs < task_contrib` seen (`walt.c:3995`). `walt_debug_initial_values()` (`walt-618/walt.h:1408`) stays print-only until verified clean. |
| Low | **`qcom_stats` DT match** | `qcom_stats.ko` loaded but unbound (`qcom_stats.c` matches `qcom,rpmh-stats`; `haotian` DT uses `qcom,rpmh-stats-v4`). Minor stats-only issue. |
| Planned | **MiCode SM8750 Modules** | Tier 1: `perfmgr` + `penalty.ko` + `msm_performance` + `dcvs_arbi`/`speed_touch` (plus missing DCVS bits); Tier 2: `mpam` (6 `.ko`) + `cdsprm` + `mem-hooks`/`mem-offline`/`llcc_perfmon`; Tier 3: `lz4asm`. |
| Low | **Unverified peripherals** | Camera full CIT/video/photo re-test (incl. 5x tele), face unlock UI enrollment/recognition, headphone jack, OTG, wireless/reverse charging, DP output, magnetic hall sensor. |

## Build Guide

### 1. Workspace Layout & Prerequisites

Clone the three branches into a single root directory (scripts default to `ROOT=/home/aric/h17/gki-7.3`):

```bash
mkdir -p /home/aric/h17/gki-7.3 && cd /home/aric/h17/gki-7.3
git clone -b meta https://github.com/aricluto/haotian-ack-6.18.git .
git clone -b kernel-6.18 https://github.com/aricluto/haotian-ack-6.18.git kernel-6.18
git clone -b sm8750-modules https://github.com/aricluto/haotian-ack-6.18.git sm8750-modules
```

Required tools and inputs:
- **Toolchain**: Android Clang/LLVM (default in `build-oot-618.sh`: `/home/aric/h17/neoteric/prebuilts/clang/host/linux-x86/clang-r596125/bin`; optional `ccache`).
- **Packing tools**: `unpack_bootimg`, `mkbootimg`, `avbtool`, `mkfs.erofs`, `lz4`, `cpio`, `python3`.
- **Stock reference inputs**:
  - Golden `modules.load` lists from stock `6.6.163` (`device/xiaomi/haotian-kernel`).
  - Original stock `boot_a.img` and `vendor_boot_a.img` backups (used as header/DTB/bootconfig/non-module ramdisk skeletons by `pack-images-618.py`).

### 2. Core GKI 6.18 Kernel & In-Tree Modules

Commit any kernel/OOT changes first so `vermagic` has no `-dirty` suffix.

```bash
export PATH=/home/aric/h17/neoteric/prebuilts/clang/host/linux-x86/clang-r596125/bin:$PATH
make -C kernel-6.18 O=../out-gki-bringup-618 \
  ARCH=arm64 LLVM=1 LLVM_IAS=1 -j$(nproc) Image modules
```

(Uses the preconfigured `out-gki-bringup-618/.config`; keep `.config.gki-defconfig-base` alongside it for `gen-modules-load-618.py`.)

### 3. Out-of-Tree Modules (incl. `sched-walt`, `msm_video`, `rmnet_shs`, `mitee_dlkm`)

Build all OOT subsystems in dependency order (stages `.ko` + `Module.symvers` under `out-oot-618/`):

```bash
bash scripts/build-oot-618.sh
```

Or rebuild specific targets (`audio_core` must precede `bt`; `rmnet_mem` and `dataipa` must precede `rmnet_core`):

```bash
bash scripts/build-oot-618.sh walt video rmnet_mem dataipa rmnet_core
```

> Available keys: `ashmem`, `sync_fence`, `hw_fence`, `msm_ext_display`, `mmrm`, `synx`, `securemsm`, `spu`, `mitee_recon`, `walt`, `stm_nfc`, `stm_st54se`, `bt`, `touch`, `display`, `camera`, `eva`, `video`, `audio_core`, `dsp`, `graphics`, `mhi`, `smem_mailbox`, `wlan_platform`, `rmnet_mem`, `rmnet_core`, `dataipa`, `wlan`.

### 4. Generate Module Staging & Dependency Tables

```bash
python3 scripts/gen-modules-load-618.py \
  --golden /home/aric/haotian-backup/tree-2026-12-19/device/xiaomi/haotian-kernel
```

Verifies topological ordering (`0` cycles), no missing `.ko`, and matching `vermagic` across `vendor_ramdisk`, `system_dlkm`, and `vendor_dlkm`.

### 5. Optional: KernelSU (`init_boot-ksu-auto.img`)

Build `kernelsu.ko` (BakaSU `CONFIG_KSU=m CONFIG_KSU_TRACEPOINT_HOOK=y`) from a clean source copy against `out-gki-bringup-618` (using `KBUILD_MODPOST_WARN=1` and `MODULE_IMPORT_NS("ANDROID_GKI_VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver")`), strip debug symbols with `llvm-strip -d`, verify `__versions` CRC match against `out-gki-bringup-618/Module.symvers`, and repack `init_boot-ksu-auto.img`.

> Note: `scripts/prelink-kernelsu-618.py` and `scripts/inject-kernelsu-618.py` are legacy helpers for `vendor_ramdisk` injection; current builds load `kernelsu.ko` via `init_boot-ksu-auto.img`.

### 6. Pack & Verify Images

```bash
python3 scripts/pack-images-618.py --verify
```

Outputs under `out-images-618/`: `boot.img`, `vendor_boot.img`, `system_dlkm.img`, `vendor_dlkm.img` (plus `init_boot-ksu-auto.img` when using KernelSU). `--verify` runs a full offline round-trip check (unpack, SHA256, AVB footer, cpio contents, `modules.load`, erofs, and SELinux xattrs).

## Flashing Notes

- Always flash the full 5 `_a` partitions together (`boot_a`, `vendor_boot_a`, `init_boot_a`, `system_dlkm_a`, `vendor_dlkm_a`).
- **Do not** reboot into `fastbootd` from 6.18 physical partitions — flash stock `boot_a`/`vendor_boot_a` in bootloader first to enter stock `fastbootd` for logical partitions.
