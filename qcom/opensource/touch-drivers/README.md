# gt9xx_driver_android
Android driver source code for gt9xx series touch controller.

## Imported Xiaomi touchscreen stack

# Xiaomi external touchscreen modules

Source ancestry:

| Module | Source | Existing Linux 6.6 port |
| --- | --- | --- |
| `xiaomi_touch.ko` | warsaw-w-oss common framework | `95f3c77a7e91` |
| `synaptics_tcm2.ko` | dada-v-oss `o2` (haotian) | `7971f561e608` |
| `goodix_core.ko` | warsaw-w-oss `warsaw/goodix_9916k` | `68c497650526` |

The C and header files retain the fixes from these kernel commits. In particular,
the dada controller keeps its legacy command translation and Linux 6.6 SPI and
trusted-touch adaptations. The common framework uses identical THP/FOD/knock/
sensorhub defines across the modules. Synaptics retains sysfs, reflash and testing;
ROM boot remains disabled as in the existing port.

## Kbuild

First merge `configs/external-base.config` into the **kernel** configuration and
rebuild the kernel and its `Module.symvers`. The fragment supplements the platform
configuration; it is not a complete device defconfig. Do not reuse symvers from a
kernel that still builds the in-tree Xiaomi modules.

With a configured ARM64 Linux 6.6 output directory and LLVM on PATH:

```sh
# Haotian: common framework + dada Synaptics, from the parent touch directory.
make -C "$KERNEL_SRC" O="$KERNEL_OUT" ARCH=arm64 LLVM=1 \
    M="$TOUCH_ROOT" CONFIG_XIAOMI_TOUCH_EXTERNAL=y \
    CONFIG_XIAOMI_TOUCH_SYNA_TCM2=m CONFIG_XIAOMI_TOUCH_GOODIX_9916K=n modules

# Build both controllers for compilation checks or multiple devices.
make -C "$KERNEL_SRC" O="$KERNEL_OUT" ARCH=arm64 LLVM=1 \
    M="$TOUCH_ROOT" CONFIG_XIAOMI_TOUCH_EXTERNAL=y \
    CONFIG_XIAOMI_TOUCH_SYNA_TCM2=m CONFIG_XIAOMI_TOUCH_GOODIX_9916K=m modules
```

`TOUCH_ROOT` is the absolute path to `qcom/opensource/touch-drivers`.
The external controller variables must be `m` or `n`; the common framework is
always a module when this stack is selected. `Kconfig` is available for
build integrations that explicitly source it. These symbols are also accepted
as Kbuild command-line variables, so editing the kernel Kconfig is unnecessary.

The parent Kbuild selects the Xiaomi branch only with
`CONFIG_XIAOMI_TOUCH_EXTERNAL=y`. Existing CLO Kbuild and Android/Kleaf defaults
remain in effect otherwise. This import adds a verified Kbuild route; the existing
CLO Android.mk and Bazel sun target do not select or package Xiaomi modules.
A ROM build using those entry points must add these modules explicitly.

## Deployment

For haotian, package `xiaomi/xiaomi_touch.ko` and
`o2/synaptics_tcm2.ko`; load the common framework before Synaptics.
The warsaw Goodix module is at `goodix_9916k/goodix_core.ko`.
Use the matching kernel, DT/DTBO and firmware; compilation alone does not validate
touch, gesture, FOD or trusted touch on the device.

Do not package the generic CLO `synaptics_tcm2.ko` alongside the Xiaomi version.
The Xiaomi Synaptics composite already contains its adapted QTS code; the generic
CLO `qts.ko` must not provide the same QTS symbols in that stack. Build-time checks
reject the in-tree Xiaomi providers to prevent duplicate exports and probe paths.

No Novatek driver is imported by this Xiaomi stack.
