# SPDX-License-Identifier: GPL-2.0-only
"""Audio kernel module configuration for Xiaomi SM8750 (miro)."""

load(":audio_modules.bzl", "audio_modules")
load(":build/sun.bzl", "arch_config_options", "arch_modules")
load(":module_mgr.bzl", "define_target_modules")

device_modules = [
]

device_config_options = [
    # keep sorted
    "CONFIG_SND_SOC_TFA986X",
    "CONFIG_TARGET_PRODUCT_MIRO",
]

def define_miro(target = "miro"):
    define_target_modules(
        target = target,
        variants = ["consolidate", "perf"],
        registry = audio_modules,
        modules = arch_modules + device_modules,
        config_options = arch_config_options + device_config_options,
    )
