# SPDX-License-Identifier: GPL-2.0-only
"""Audio kernel module configuration for Xiaomi SM8750 (piano)."""

load(":audio_modules.bzl", "audio_modules")
load(":build/sun.bzl", "arch_config_options", "arch_modules")
load(":module_mgr.bzl", "define_target_modules")

device_modules = [
    # keep sorted
    "fs19xx_dlkm",
]

device_config_options = [
    # keep sorted
    "CONFIG_TARGET_PRODUCT_PIANO",
]

def define_piano(target = "piano"):
    define_target_modules(
        target = target,
        variants = ["consolidate", "perf"],
        registry = audio_modules,
        modules = arch_modules + device_modules,
        config_options = arch_config_options + device_config_options,
    )
