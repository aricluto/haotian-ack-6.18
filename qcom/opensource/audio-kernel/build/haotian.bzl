# SPDX-License-Identifier: GPL-2.0-only
"""Audio kernel module configuration for Xiaomi 15 Pro (haotian)."""

load(":audio_modules.bzl", "audio_modules")
load(":build/sun.bzl", "arch_config_options", "arch_modules")
load(":module_mgr.bzl", "define_target_modules")

device_modules = [
    # keep sorted
    "cs35l43_dlkm",
]

device_config_options = [
    # keep sorted
    "CONFIG_TARGET_PRODUCT_HAOTIAN",
]

def define_haotian(target = "haotian"):
    define_target_modules(
        target = target,
        variants = ["consolidate", "perf"],
        registry = audio_modules,
        modules = arch_modules + device_modules,
        config_options = arch_config_options + device_config_options,
    )
