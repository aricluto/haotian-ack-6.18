load(":video_modules.bzl", "video_driver_modules")
load(":video_driver_build.bzl", "define_lunch_target_variant_modules")
load("//kernel/xiaomi/sm8750:target_variants.bzl", "get_all_la_variants")

def define_target_modules():
    for (target, variant) in get_all_la_variants():
        define_lunch_target_variant_modules(
            target = target,
            variant = variant,
            registry = video_driver_modules,
            # Xiaomi Android.mk and the device load list select msm_video.
            modules = ["msm_video"] if target == "sun" else ["msm_video", "video"],
        )
