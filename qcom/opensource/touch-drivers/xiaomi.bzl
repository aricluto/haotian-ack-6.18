# SPDX-License-Identifier: GPL-2.0-only
"""Multi-device Kleaf DDK definitions for Xiaomi SM8750 touch drivers."""

load("//build/kernel/kleaf:kernel.bzl", "ddk_module", "ddk_submodule")

_XIAOMI_TOUCH_CORE_SRCS = [
    # keep sorted
    "xiaomi/xiaomi_touch_core.c",
    "xiaomi/xiaomi_touch_device.c",
    "xiaomi/xiaomi_touch_evdev.c",
    "xiaomi/xiaomi_touch_knock_data.c",
    "xiaomi/xiaomi_touch_mode.c",
    "xiaomi/xiaomi_touch_operations.c",
    "xiaomi/xiaomi_touch_proc.c",
    "xiaomi/xiaomi_touch_sys.c",
]

_XIAOMI_TOUCH_COMMON_DEFINES = [
    # keep sorted
    "CONFIG_TRUSTED_TOUCH",
    "TOUCH_FOD_SUPPORT",
    "TOUCH_KNOCK_SUPPORT",
    "TOUCH_SENSORHUB_SUPPORT",
    "TOUCH_SPI_CS_CLK_DELAY",
    "TOUCH_THP_SUPPORT",
]

_XIAOMI_TOUCH_SYNA_TCM2_DEVICE = struct(
    hdr_globs = [
        "include/**/*.h",
        "o2/**/*.h",
        "xiaomi/*.h",
    ],
    includes = [
        "include",
        "o2",
        "o2/tcm",
        "xiaomi",
    ],
    common_defines = _XIAOMI_TOUCH_COMMON_DEFINES,
    ic_modules = [
        struct(
            name = "synaptics_tcm2",
            out = "synaptics_tcm2.ko",
            srcs = [
                # keep sorted
                "o2/qts/qts_core.c",
                "o2/syna_tcm2.c",
                "o2/syna_tcm2_cdev.c",
                "o2/syna_tcm2_platform_spi.c",
                "o2/syna_tcm2_sysfs.c",
                "o2/syna_tcm2_testing.c",
                "o2/syna_xiaomi_driver.c",
                "o2/tcm/synaptics_touchcom_core_v1.c",
                "o2/tcm/synaptics_touchcom_core_v2.c",
                "o2/tcm/synaptics_touchcom_func_base.c",
                "o2/tcm/synaptics_touchcom_func_reflash.c",
                "o2/tcm/synaptics_touchcom_func_romboot.c",
                "o2/tcm/synaptics_touchcom_func_touch.c",
            ],
            extra_defines = [
                # keep sorted
                "CONFIG_TOUCHSCREEN_SYNA_TCM2_REFLASH",
                "CONFIG_TOUCHSCREEN_SYNA_TCM2_SYSFS",
                "CONFIG_TOUCHSCREEN_SYNA_TCM2_TESTING",
            ],
        ),
    ],
)

_XIAOMI_TOUCH_GOODIX_9916K_DEVICE = struct(
    hdr_globs = [
        "goodix_9916k/*.h",
        "include/**/*.h",
        "xiaomi/*.h",
    ],
    includes = [
        "goodix_9916k",
        "include",
        "xiaomi",
    ],
    common_defines = [
        # keep sorted
        "TOUCH_FOD_SUPPORT",
        "TOUCH_KNOCK_SUPPORT",
        "TOUCH_THP_SUPPORT",
    ],
    ic_modules = [
        struct(
            name = "goodix_core",
            out = "goodix_core.ko",
            srcs = [
                # keep sorted
                "goodix_9916k/goodix_brl_fwupdate.c",
                "goodix_9916k/goodix_brl_hw.c",
                "goodix_9916k/goodix_brl_i2c.c",
                "goodix_9916k/goodix_brl_normalize_coeffi_update.c",
                "goodix_9916k/goodix_brl_spi.c",
                "goodix_9916k/goodix_cfg_bin.c",
                "goodix_9916k/goodix_ts_core.c",
                "goodix_9916k/goodix_ts_gesture.c",
                "goodix_9916k/goodix_ts_inspect.c",
                "goodix_9916k/goodix_ts_tools.c",
                "goodix_9916k/goodix_ts_utils.c",
            ],
            extra_defines = [],
        ),
    ],
)

_XIAOMI_TOUCH_FOCALTECH_3685G_DEVICE = struct(
    hdr_globs = [
        "focaltech_3685g/**/*.h",
        "include/**/*.h",
        "xiaomi/*.h",
    ],
    includes = [
        "focaltech_3685g",
        "focaltech_3685g/focaltech_test",
        "focaltech_3685g/include",
        "include",
        "xiaomi",
    ],
    common_defines = [
        # keep sorted
        "TOUCH_FOD_SUPPORT",
        "TOUCH_KNOCK_SUPPORT",
        "TOUCH_THP_SUPPORT",
    ],
    ic_modules = [
        struct(
            name = "focaltech_touch_3685g_1",
            out = "focaltech_touch_3685g_1.ko",
            srcs = [
                # keep sorted
                "focaltech_3685g/focaltech_core.c",
                "focaltech_3685g/focaltech_debug.c",
                "focaltech_3685g/focaltech_esdcheck.c",
                "focaltech_3685g/focaltech_ex_fun.c",
                "focaltech_3685g/focaltech_ex_mode.c",
                "focaltech_3685g/focaltech_flash_spi.c",
                "focaltech_3685g/focaltech_gesture.c",
                "focaltech_3685g/focaltech_point_report_check.c",
                "focaltech_3685g/focaltech_proximity.c",
                "focaltech_3685g/focaltech_spi_v3.c",
                "focaltech_3685g/focaltech_test/focaltech_test.c",
                "focaltech_3685g/focaltech_test/focaltech_test_ini.c",
                "focaltech_3685g/focaltech_test/supported_ic/focaltech_test_ft3685g.c",
            ],
            extra_defines = [],
        ),
    ],
)

_XIAOMI_TOUCH_NT36532_DEVICE = struct(
    hdr_globs = [
        "include/**/*.h",
        "nt36532/*.h",
        "xiaomi/*.h",
    ],
    includes = [
        "include",
        "nt36532",
        "xiaomi",
    ],
    common_defines = [
        # keep sorted
        "TOUCH_KNOCK_SUPPORT",
        "TOUCH_THP_SUPPORT",
    ],
    ic_modules = [
        struct(
            name = "nt36532_touch",
            out = "nt36532_touch.ko",
            srcs = [
                # keep sorted
                "nt36532/nt36xxx.c",
                "nt36532/nt36xxx_ext_proc.c",
                "nt36532/nt36xxx_fw_update.c",
                "nt36532/nt36xxx_mp_ctrlram.c",
            ],
            extra_defines = [],
        ),
    ],
)

_XIAOMI_TOUCH_BIXI_O8_DEVICE = struct(
    hdr_globs = [
        "include/**/*.h",
        "o8/goodix_sec/*.h",
        "o8/syna_tcm2_pri/**/*.h",
        "xiaomi/*.h",
    ],
    includes = [
        "include",
        "o8/goodix_sec",
        "o8/syna_tcm2_pri",
        "o8/syna_tcm2_pri/tcm",
        "xiaomi",
    ],
    common_defines = [
        # keep sorted
        "CONFIG_TRUSTED_TOUCH",
        "TOUCH_FOD_SUPPORT",
        "TOUCH_KNOCK_SUPPORT",
        "TOUCH_SPI_CS_CLK_DELAY",
        "TOUCH_THP_SUPPORT",
    ],
    ic_modules = [
        struct(
            name = "synaptics_tcm2",
            out = "synaptics_tcm2.ko",
            srcs = [
                # keep sorted
                "o8/syna_tcm2_pri/syna_tcm2.c",
                "o8/syna_tcm2_pri/syna_tcm2_cdev.c",
                "o8/syna_tcm2_pri/syna_tcm2_platform_spi.c",
                "o8/syna_tcm2_pri/syna_tcm2_sysfs.c",
                "o8/syna_tcm2_pri/syna_tcm2_testing.c",
                "o8/syna_tcm2_pri/syna_xiaomi_driver.c",
                "o8/syna_tcm2_pri/tcm/synaptics_touchcom_core_v1.c",
                "o8/syna_tcm2_pri/tcm/synaptics_touchcom_core_v2.c",
                "o8/syna_tcm2_pri/tcm/synaptics_touchcom_func_base.c",
                "o8/syna_tcm2_pri/tcm/synaptics_touchcom_func_reflash.c",
                "o8/syna_tcm2_pri/tcm/synaptics_touchcom_func_romboot.c",
                "o8/syna_tcm2_pri/tcm/synaptics_touchcom_func_touch.c",
            ],
            extra_defines = [
                # keep sorted
                "CONFIG_TOUCHSCREEN_SYNA_TCM2_REFLASH",
                "CONFIG_TOUCHSCREEN_SYNA_TCM2_SYSFS",
                "CONFIG_TOUCHSCREEN_SYNA_TCM2_TESTING",
            ],
        ),
        struct(
            name = "goodix_core",
            out = "goodix_core.ko",
            srcs = [
                # keep sorted
                "o8/goodix_sec/goodix_brl_fwupdate.c",
                "o8/goodix_sec/goodix_brl_hw.c",
                "o8/goodix_sec/goodix_brl_i2c.c",
                "o8/goodix_sec/goodix_brl_spi.c",
                "o8/goodix_sec/goodix_cfg_bin.c",
                "o8/goodix_sec/goodix_ts_core.c",
                "o8/goodix_sec/goodix_ts_gesture.c",
                "o8/goodix_sec/goodix_ts_inspect.c",
                "o8/goodix_sec/goodix_ts_tools.c",
                "o8/goodix_sec/goodix_ts_utils.c",
                "o8/goodix_sec/goodix_xiaomi_driver.c",
            ],
            extra_defines = [],
        ),
    ],
)

_XIAOMI_TOUCH_DEVICES = {
    "annibale": _XIAOMI_TOUCH_GOODIX_9916K_DEVICE,
    "bixi": _XIAOMI_TOUCH_BIXI_O8_DEVICE,
    "dada": _XIAOMI_TOUCH_SYNA_TCM2_DEVICE,
    "haotian": _XIAOMI_TOUCH_SYNA_TCM2_DEVICE,
    "miro": _XIAOMI_TOUCH_FOCALTECH_3685G_DEVICE,
    "piano": _XIAOMI_TOUCH_NT36532_DEVICE,
    "warsaw": _XIAOMI_TOUCH_GOODIX_9916K_DEVICE,
    "xuanyuan": _XIAOMI_TOUCH_SYNA_TCM2_DEVICE,
}

def _common_deps(target):
    return [
        "//kernel/xiaomi/sm8750:all_headers",
        "//kernel/xiaomi/sm8750:hwid_headers",
        "//kernel/xiaomi/sm8750-modules/qcom/opensource/display-drivers:{}_display_drivers".format(target),
    ]

def define_xiaomi_touch(platform, variant, device = "haotian"):
    """Define Xiaomi touch core and IC submodules for a SM8750 device."""
    if device not in _XIAOMI_TOUCH_DEVICES:
        fail("Unknown Xiaomi touch device: {}".format(device))

    profile = _XIAOMI_TOUCH_DEVICES[device]
    headers = native.glob(profile.hdr_globs)
    target = "{}_{}".format(platform, variant)
    deps = _common_deps(target)

    core_target = "{}_xiaomi_touch".format(target)
    ddk_submodule(
        name = core_target,
        out = "xiaomi_touch.ko",
        srcs = _XIAOMI_TOUCH_CORE_SRCS,
        hdrs = headers,
        includes = profile.includes,
        local_defines = profile.common_defines,
        deps = deps,
    )

    submodule_deps = [":" + core_target]
    for ic in profile.ic_modules:
        ic_target = "{}_{}".format(target, ic.name)
        ddk_submodule(
            name = ic_target,
            out = ic.out,
            srcs = ic.srcs,
            hdrs = headers,
            includes = profile.includes,
            local_defines = profile.common_defines + ic.extra_defines,
            deps = deps,
        )
        submodule_deps.append(":" + ic_target)

    ddk_module(
        name = "{}_touch_modules".format(target),
        kernel_build = "//kernel/xiaomi/sm8750:{}".format(target),
        visibility = ["//visibility:public"],
        deps = submodule_deps,
    )
