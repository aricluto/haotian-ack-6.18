# haotian-ack-6.18 (WIP)

Xiaomi 15 Pro (`haotian` / SM8750) — Android Common Kernel **6.18.39** bring-up.

> **Status: WIP** — Daily-bootable core with TEE/Weaver/lockscreen, Face Unlock SHM (`mifaced`), camera (all 4 sensors incl. 5x tele + EVA/CVP preview), audio/mic, vibration, Wi-Fi, 5G mobile data, Bluetooth, GLINK/ADSP stability, and root working.
> Latest tested build: `6.18.39-4k-g6bb14bd67012` (slot `_a`, Android 15 / OS4.0.4.0 vendor, KernelSU root, 40s boot).

## Branches

| Branch | Purpose |
| --- | --- |
| `kernel-6.18` | GKI 6.18 core kernel (default branch, synced at `6bb14bd67` + README) |
| `sm8750-modules` | Out-of-tree Qualcomm / Xiaomi kernel modules (synced at `03287a6`) |
| `meta` | Build/pack scripts, configs, and authoritative `mitee_dlkm` (`out-mitee-ida/recon/`, synced at `b558672`) |

## Working / Fixed

- **Boot & Stability**: Boots cleanly to Android (`sys.boot_completed=1` in 27s); `of_iommu` NULL crash and MiTEE stack-protector panic fixed.
- **Root**: KernelSU (`init_boot-ksu-auto.img`, `u:r:ksu:s0`).
- **Wi-Fi**: `qca_cld3_peach_v2`, `wlan0` 5 GHz connected (`btpower` shared `sw_ctrl` pinctrl fix); `cnss2` retries transient QMI `-EAGAIN` (`-11`) on WLFW requests (`481ccf4`), eliminating intermittent FW-ready timeout at boot.
- **Mobile Data**: `selinux_policycap_netlink_xperm()` returns `false` to match stock 6.6 (`dd1c9be05`); `rmnet_data0..3` auto-created, `mDataConnectionState=2`, IPv4 + IPv6, `ping 223.5.5.5` 0% loss.
- **Bluetooth**: `/dev/ttyHS0` & `/dev/ttyHS5` restored (`88c5ade30` + `meta` `d75dd90`); auto-connects at boot (`STATE_CONNECTED` / `OPEN(3)`).
- **GLINK / ADSP Stability**: `qcom_glink_smem_register()` calls `qcom_glink_native_start()` (`862eb272c`) and advertises `GLINK_FEATURE_ZERO_COPY` (`b30ff7815`); `rpmsg_ctrl.0.0` present on `adsp`, `cdsp`, and `mss`, no SSR storm / `HALF_WATCHDOG` freeze observed.
- **TEE / Weaver / Lockscreen**: Reconstructed `mitee_dlkm` (`out-mitee-ida/recon/`), `/dev/tee0` & `/dev/teepriv0`, `tee-supplicant` alive, `vendor.mitee_vm.boot_completed=1`, `rpmb_state=1`, `weaver read OK`, Gatekeeper synthetic password verification OK, PIN lockscreen unlock confirmed.
- **Face Unlock (`mifaced`) SHM**: Fixed dynamic `vmalloc` SHM tail-page `mmap` rounding (`meta` `e7b6897` + `433660f`); `load face_ta, ret: success`, `init_share_buffer` succeeds, `enumerateEnrollments`/`getAuthenticatorId` OK, zero `0xFFFF000C` / `0xffff0006` errors (enrollment/unlock UI re-test pending).
- **Camera & EVA/CVP**: All 4 sensors (`ovx9100` wide, `ov32b40` front, `s5kjn1` ultra, `imx858` 5x tele) + `sem1217s` OIS probe cleanly via dynamic TLMM GPIO remapping in `cam_res_mgr` (`d9b22db`); `msm-eva.ko` ported (`639bcbe`, `meta` `b558672`) and fixed `of_iommu_get_resv_regions()` (`4a0620740`) so `/dev/cvp` initializes cleanly (`EVA.FIRMWARE.4.1-23`), DMM/WARP sessions start, and `StreamOn` runs with zero `CreateEVASession` / `SIGABRT` errors.
- **Audio & Mic**: `sun-mtp-snd-card` registered (`card_state=1`), `cs35l43` DSP firmware loaded & calibrated, `cs40l26-codec.2.auto` bound; speaker, earpiece, and mic confirmed working.
- **Vibration**: Fixed by sound card bring-up (`card_state=1`); `feedback 1` and `prebaked 0` complete with `upload_ret=0`, `TRIGGER_CP`, `COMPLETE_MBOX`, `erase_ret=0`.
- **NFC (partial)**: `stm_nfc_i2c` & `stm_st54se_gpio` loaded, `/dev/st21nfc` & `st54spi_gpio` present, `nfc.initialized=true`, `Nfc is enabled` (see remaining bug below).
- **Log & PM Noise Cleanup**: `qrtr/ns.c` continues `DEL_CLIENT` broadcast past `-ENOSPC` and ratelimits/details failing `node:port` (identified `1:16487` svc 60); `mi_disp` backlight updates moved to `DEBUG`; `cnss2` skips DRV fast-suspend when `CONFIG_MHI_BUS_MISC` is absent (stops 1 Hz `-95` thrash); `gsi` stop-retry downgraded to `GSIDBG`.

## Remaining Bugs

| Priority | Area | Status / Notes |
| --- | --- | --- |
| Medium | **GPS** | No fix (`sv is used in fix=0`) in same environment where stock 6.6 locks normally. |
| Low | **NFC I2C** | `st21nfc_dev_read/write` logs `i2c_master_recv/send returned -107`. |
| Low | **Light Sensor DAC** | `CIT 29` only updates BackDAC; `TCS3720ALSPRX Cct Sensor` stuck at `2500.00`. |
| Low | **MiTEE hardening & watch items** | `miteelog` exits 255 (`proc file not found!`); monitor `SNS_SEE_L_0_4` I2C timeout and `qrtr` local server `1:16487` (svc 60) returning `-ENOSPC`; `recon/` has deferred audit items. |
| Low | **Unverified peripherals** | Camera full CIT/video/photo re-test (incl. 5x tele), `msm_video.ko` (hardware video codec not yet added), face unlock UI enrollment/recognition, headphone jack, OTG, wireless/reverse charging, DP output, magnetic hall sensor. |

## Flashing Notes

- Always flash the full 5 `_a` partitions together (`boot_a`, `vendor_boot_a`, `init_boot_a`, `system_dlkm_a`, `vendor_dlkm_a`).
- **Do not** reboot into `fastbootd` from 6.18 physical partitions — flash stock `boot_a`/`vendor_boot_a` in bootloader first to enter stock `fastbootd` for logical partitions.
