# haotian-ack-6.18 (WIP)

Xiaomi 15 Pro (`haotian` / SM8750) — Android Common Kernel **6.18.39** bring-up.

> **Status: WIP** — Bootable core with TEE/Weaver/lockscreen, audio/mic, vibration, Wi-Fi, and root working.
> Latest tested build: `6.18.39-4k-gbc195e8869e5` (slot `_a`, Android 15 / OS4.0.4.0 vendor, KernelSU root).

## Branches

| Branch | Purpose |
| --- | --- |
| `kernel-6.18` | GKI 6.18 core kernel (default branch) |
| `sm8750-modules` | Out-of-tree Qualcomm / Xiaomi kernel modules |
| `meta` | Build/pack scripts, configs, and authoritative `mitee_dlkm` (`out-mitee-ida/recon/`, synced at `3328ad5`) |

## Working / Fixed

- **Boot & Stability**: Boots cleanly to Android (`sys.boot_completed=1`), stable past lockscreen; `of_iommu` NULL crash and MiTEE stack-protector panic fixed.
- **Root**: KernelSU (`init_boot-ksu-auto.img`, `u:r:ksu:s0`).
- **Wi-Fi**: `qca_cld3_peach_v2`, `wlan0` 5 GHz connected (`btpower` shared `sw_ctrl` pinctrl fix).
- **TEE / Weaver / Lockscreen**: Reconstructed `mitee_dlkm` (`out-mitee-ida/recon/`), `/dev/tee0` & `/dev/teepriv0`, `tee-supplicant` alive, `vendor.mitee_vm.boot_completed=1`, `mitee-task/0` unblocked (`mitee_supp_send` short-buffer fix), `weaver read OK`, Gatekeeper synthetic password verification OK, PIN lockscreen unlock confirmed.
- **Audio & Mic**: `sun-mtp-snd-card` registered (`card_state=1`), `cs35l43` DSP firmware loaded & calibrated, `cs40l26-codec.2.auto` bound; speaker, earpiece, and mic confirmed working.
- **Vibration**: Fixed by sound card bring-up (`card_state=1`); `feedback 1` and `prebaked 0` complete with `upload_ret=0`, `TRIGGER_CP`, `COMPLETE_MBOX`, `erase_ret=0` (confirmed live).
- **NFC (partial)**: `stm_nfc_i2c` & `stm_st54se_gpio` loaded, `/dev/st21nfc` & `/dev/st54spi_gpio` present, `nfc.initialized=true`, `Nfc is enabled` (see remaining bug below).

## Remaining Bugs

| Priority | Area | Status / Notes |
| --- | --- | --- |
| High | **Bluetooth** | Missing `/dev/ttyHS*` (`qcom,msm-geni-serial-hs` at `898000`/`a98000`); `IBluetoothHci/default` unavailable. Needs stock `msm_geni_serial.c` port. |
| High | **Mobile Data** | `SETUP_DATA_CALL` previously returned `OEM_DCFAILCAUSE_4` (`0x1004`); needs re-test with `mobile_data=1` enabled. |
| Medium | **Camera Preview / Tele 5x** | Rear/front/ultra capture previously passed, preview & ultra-tele (`CIT 32`) failed (`CamX::Session::StreamOn` abort observed once). |
| Medium | **GPS** | No fix (`sv is used in fix=0`) in same environment where stock 6.6 locks normally. |
| Medium | **Face Unlock (`mifaced`)** | TA loads without blocking, but logs `can not allocate ion buffer, res: 0xFFFF000C` (likely `mitee_memory_alloc_owned()` 6.18 `tee_shm` `kaddr == NULL` / `id == -1`). |
| Low | **NFC I2C** | `st21nfc_dev_read/write` logs `i2c_master_recv/send returned -107`. |
| Low | **Light Sensor DAC** | `CIT 29` only updates BackDAC; `TCS3720ALSPRX Cct Sensor` stuck at `2500.00`. |
| Low | **MiTEE hardening & `miteelog`** | `miteelog` exits 255 (`proc file not found!`); `recon/` still has deferred audit items (hand-written `extern`s, lock splitting, `mitee_rpc_i2c` bounce buffer, TUI endpoint isolation/poll). |
| Low | **Unverified peripherals** | Headphone jack, OTG, wireless/reverse charging, DP output, magnetic hall sensor (awaiting hardware/accessories). |

## Flashing Notes

- Always flash the full 5 `_a` partitions together (`boot_a`, `vendor_boot_a`, `init_boot_a`, `system_dlkm_a`, `vendor_dlkm_a`).
- **Do not** reboot into `fastbootd` from 6.18 physical partitions — flash stock `boot_a`/`vendor_boot_a` in bootloader first to enter stock `fastbootd` for logical partitions.
- Note: local `kernel-6.18` (`bc195e886`) and `sm8750-modules` (`6ddbc1e`) are ahead of the GitHub branches; `meta` is synced at `3328ad5`.
