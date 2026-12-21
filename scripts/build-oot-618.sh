#!/bin/bash
# haotian (SM8750) ACK 6.18 Phase 3 unified out-of-tree module build script.
#
# Builds sm8750-modules subsystems (clone at /home/aric/h17/gki-7.3/sm8750-modules)
# against the configured 6.18 bring-up kernel build tree, chains OOT
# Module.symvers automatically, passes the vendored include/qcom-vendor
# include directory, and stages all .ko + Module.symvers under
# /home/aric/h17/gki-7.3/out-oot-618/ (kernel out dir stays untouched).
#
# Usage: build-oot-618.sh [module-key ...]
#   module-key: ashmem | sync_fence | hw_fence | msm_ext_display | mmrm | synx | securemsm | touch | display | graphics | dsp | camera | mhi | smem_mailbox | wlan_platform | rmnet_mem | dataipa | wlan
#   default: build all in dependency order.
set -euo pipefail

ROOT=/home/aric/h17/gki-7.3
KSRC=$ROOT/kernel-6.18
KOUT=${KOUT:-$ROOT/out-gki-bringup-618}
OOT=${OOT:-$ROOT/sm8750-modules/qcom/opensource}
STAGE=${STAGE:-$ROOT/out-oot-618}
CLANG_BIN=/home/aric/h17/neoteric/prebuilts/clang/host/linux-x86/clang-r596125/bin
JOBS=${JOBS:-12}
export PATH="$CLANG_BIN:$PATH"
export CCACHE_DIR=${CCACHE_DIR:-$ROOT/ccache}
mkdir -p "$STAGE"

CC_ARG="clang"
if command -v ccache >/dev/null 2>&1; then
  CC_ARG="ccache clang"
fi

COMMON_ARGS=(
  ARCH=arm64 LLVM=1 LLVM_IAS=1 CC="$CC_ARG"
  O="$KOUT"
  CONFIG_ARCH_SUN=y
)

all_keys=(ashmem sync_fence hw_fence msm_ext_display mmrm synx securemsm spu mitee_recon stm_nfc stm_st54se touch display graphics dsp camera eva video audio_core bt rmnet_mem dataipa rmnet_core rmnet_aps rmnet_offload rmnet_perf rmnet_perf_tether rmnet_sch rmnet_shs rmnet_wlan smem_mailbox wlan_platform wlan plat_common perf_actuator vip_sched mist rtg xr_qi walt perfmgr msm_performance dcvs_scmi dcvs_arbi sched_penalty mi_game xr_qs mi_wq_dynamic_priority mi_wmark mi_mempool dynamic_readahead scene_swappiness millet_core binder_gki millet_pkg millet_binder millet_hs millet_sig millet_oem_cgroup mpam cdsprm mem_ext unfairmem mi_reclaim perf_helper thermal_pause lz4asm mi_mtmr)
if [ "$#" -gt 0 ]; then
  keys=("$@")
else
  keys=("${all_keys[@]}")
fi

declare -A MODDIR=(
  [ashmem]="$OOT/ashmem"
  [sync_fence]="$OOT/mm-drivers/sync_fence"
  [hw_fence]="$OOT/mm-drivers/hw_fence"
  [msm_ext_display]="$OOT/mm-drivers/msm_ext_display"
  [mmrm]="$OOT/mmrm-driver"
  [synx]="$OOT/synx-kernel"
  [securemsm]="$OOT/securemsm-kernel"
  [spu]="$OOT/spu-kernel"
  [mitee_recon]="$ROOT/out-mitee-ida/recon"
  [walt]="$ROOT/walt-618"
  [perfmgr]="$ROOT/mihw-618/perfmgr"
  [msm_performance]="$ROOT/mihw-618/msm_performance"
  [dcvs_scmi]="$ROOT/mihw-618/dcvs_scmi"
  [dcvs_arbi]="$ROOT/mihw-618/dcvs_arbi"
  [sched_penalty]="$ROOT/mihw-618/penalty"
  [plat_common]="$ROOT/mihw-618/plat_common"
  [perf_actuator]="$ROOT/mihw-618/perf_actuator"
  [mist]="$ROOT/mihw-618/mist"
  [vip_sched]="$ROOT/mihw-618/vip_sched"
  [mi_game]="$ROOT/mihw-618/mi_game"
  [rtg]="$ROOT/mihw-618/rtg"
  [xr_qi]="$ROOT/mihw-618/xr_qi"
  [xr_qs]="$ROOT/mihw-618/xr_qs"
  [mi_wq_dynamic_priority]="$ROOT/mihw-618/mi_wq_dynamic_priority"
  [mi_wmark]="$ROOT/mihw-618/mi_wmark"
  [mi_mempool]="$ROOT/mihw-618/mi_mempool"
  [dynamic_readahead]="$ROOT/mihw-618/dynamic_readahead"
  [scene_swappiness]="$ROOT/mihw-618/scene_swappiness"
  [millet_core]="$ROOT/mihw-618/millet_core"
  [binder_gki]="$ROOT/mihw-618/binder_gki"
  [millet_pkg]="$ROOT/mihw-618/millet_pkg"
  [millet_binder]="$ROOT/mihw-618/millet_binder"
  [millet_hs]="$ROOT/mihw-618/millet_hs"
  [millet_sig]="$ROOT/mihw-618/millet_sig"
  [millet_oem_cgroup]="$ROOT/mihw-618/millet_oem_cgroup"
  [mpam]="$ROOT/mihw-618/mpam"
  [cdsprm]="$ROOT/mihw-618/cdsprm"
  [mem_ext]="$ROOT/mihw-618/mem_ext"
  [unfairmem]="$ROOT/mihw-618/unfairmem"
  [mi_reclaim]="$ROOT/mihw-618/mi_reclaim"
  [perf_helper]="$ROOT/mihw-618/perf_helper"
  [thermal_pause]="$ROOT/mihw-618/thermal_pause"
  [lz4asm]="$ROOT/mihw-618/lz4asm"
  [mi_mtmr]="$ROOT/mihw-618/mi_mtmr"
  [stm_nfc]="$ROOT/sm8750-modules/st/opensource/driver"
  [stm_st54se]="$ROOT/sm8750-modules/st/opensource/eSE-driver"
  [bt]="$OOT/bt-kernel"
  [touch]="$OOT/touch-drivers"
  [display]="$OOT/display-drivers"
  [graphics]="$OOT/graphics-kernel"
  [dsp]="$OOT/dsp-kernel"
  [camera]="$OOT/camera-kernel"
  [eva]="$OOT/eva-kernel/msm"
  [video]="$OOT/video-driver/msm_video"
  [audio_core]="$OOT/audio-kernel"
  [mhi]="$OOT/mhi-host/host"
  [smem_mailbox]="$OOT/data-kernel/drivers/smem-mailbox"
  [wlan_platform]="$OOT/wlan/platform"
  [rmnet_mem]="$OOT/datarmnet-ext/mem"
  [rmnet_core]="$OOT/datarmnet/core"
  [rmnet_aps]="$OOT/datarmnet-ext/aps"
  [rmnet_offload]="$OOT/datarmnet-ext/offload"
  [rmnet_perf]="$OOT/datarmnet-ext/perf"
  [rmnet_perf_tether]="$OOT/datarmnet-ext/perf_tether"
  [rmnet_sch]="$OOT/datarmnet-ext/sch"
  [rmnet_shs]="$OOT/datarmnet-ext/shs"
  [rmnet_wlan]="$OOT/datarmnet-ext/wlan"
  [dataipa]="$OOT/dataipa/drivers/platform/msm"
  [wlan]="$OOT/wlan/qcacld-3.0"
)

extra_symvers() {
  local files=()
  while IFS= read -r f; do files+=("$f"); done < <(
    find "$STAGE" -name Module.symvers -type f 2>/dev/null | sort)
  if [ "${#files[@]}" -gt 0 ]; then
    local IFS=' '
    echo "KBUILD_EXTRA_SYMBOLS=${files[*]}"
  fi
}

EXTRA_VARS_FOR() {
  case "$1" in
    ashmem)
      echo "" ;;
    sync_fence)
      echo "SYNC_FENCE_ROOT=$OOT/mm-drivers/" ;;
    hw_fence)
      echo "MSM_HW_FENCE_ROOT=$OOT/mm-drivers/" ;;
    msm_ext_display)
      echo "MSM_EXT_DISPLAY_ROOT=$OOT/mm-drivers/" ;;
    mmrm)
      echo "MMRM_ROOT=$OOT/mmrm-driver" ;;
    synx)
      echo "SYNX_ROOT=$OOT/synx-kernel" ;;
    securemsm)
      echo "SSG_MODULE_ROOT=$OOT/securemsm-kernel" ;;
    spu)
      echo "SPU_ROOT=$OOT/spu-kernel" ;;
    mitee_recon)
      echo "KBUILD_MODPOST_WARN=1" ;;
    walt|perfmgr|msm_performance|dcvs_scmi|dcvs_arbi|sched_penalty|plat_common|perf_actuator|mist|vip_sched|mi_game|rtg|xr_qi|xr_qs|mi_wq_dynamic_priority|mi_wmark|mi_mempool|dynamic_readahead|scene_swappiness|millet_core|binder_gki|millet_pkg|millet_binder|millet_hs|millet_sig|millet_oem_cgroup|mpam|cdsprm|mem_ext|unfairmem|mi_reclaim|perf_helper|thermal_pause|lz4asm|mi_mtmr)
      echo "" ;;
    stm_nfc)
      echo "NFC_ROOT=$ROOT/sm8750-modules/st/opensource/driver CONFIG_NFC_STM_SECURE_PERIPHERAL=y" ;;
    stm_st54se)
      echo "" ;;
    bt)
      echo "BT_ROOT=$OOT/bt-kernel KERNEL_SRC=$KSRC" ;;
    touch)
      echo "CONFIG_XIAOMI_TOUCH_EXTERNAL=y CONFIG_XIAOMI_TOUCH_SYNA_TCM2=m" ;;
    display)
      echo "DISPLAY_ROOT=$OOT/display-drivers CONFIG_DRM_MSM=m MODNAME=msm_drm" ;;
    camera)
      echo "CAMERA_KERNEL_ROOT=$OOT/camera-kernel KERNEL_ROOT=$KSRC MODNAME=camera" ;;
    eva)
      echo "EVA_ROOT=$OOT/eva-kernel" ;;
    video)
      echo "VIDEO_ROOT=$OOT/video-driver" ;;
    audio_core)
      echo "AUDIO_ROOT=$OOT/audio-kernel AUDIO_CORE_ONLY=1 KERNEL_SRC=$KSRC MODNAME=audio_core" ;;
    dsp)
      echo "DSP_ROOT=$OOT/dsp-kernel" ;;
    graphics)
      echo "KGSL_PATH=$OOT/graphics-kernel KERNEL_SRC=$KSRC" ;;
    mhi)
      echo "CONFIG_MHI_BUS=m" ;;
    smem_mailbox)
      echo "SMEM_MAILBOX_ROOT=$OOT/data-kernel/drivers/smem-mailbox" ;;
    wlan_platform)
      echo "WLAN_PLATFORM_ROOT=$OOT/wlan/platform" ;;
    rmnet_mem)
      echo "" ;;
    rmnet_core)
      echo "DATARMNET_ROOT=$OOT" ;;
    rmnet_aps|rmnet_offload|rmnet_perf|rmnet_perf_tether|rmnet_sch|rmnet_shs|rmnet_wlan)
      echo "RMNET_CORE_INC_DIR=$OOT/datarmnet/core" ;;
    dataipa)
      echo "KP_MODULE_ROOT=$OOT/dataipa/drivers/platform/msm" ;;
    wlan)
      echo "WLAN_ROOT=$OOT/wlan/qcacld-3.0 WLAN_PROFILE=peach_v2 DYNAMIC_SINGLE_CHIP=peach_v2 MODNAME=qca_cld3_peach_v2 DEVNAME=peach_v2 CONFIG_IPA_OUT_OF_TREE=y CONFIG_QCA_CLD_WLAN_PROFILE=sun_gki_peach-v2 CONFIG_QCA_WIFI_ISOC=0 CONFIG_QCA_WIFI_2_0=1 CONFIG_QCA_CLD_WLAN=m" ;;
    *)
      echo "ERROR: unknown module key '$1'" >&2; exit 2 ;;
  esac
}

for key in "${keys[@]}"; do
  moddir=${MODDIR[$key]:-}
  if [ -z "$moddir" ] || [ ! -d "$moddir" ]; then
    echo "ERROR: module dir for '$key' not found: $moddir" >&2
    exit 2
  fi
  # clean previous staging for this subsystem
  rm -rf "$STAGE/$key"
  mkdir -p "$STAGE/$key"
  vars=$(EXTRA_VARS_FOR "$key")
  sym=$(extra_symvers || true)
  kcflags="-I$KSRC/include/qcom-vendor"
  if [ "$key" = "wlan" ]; then
    kcflags="$kcflags -Wno-address-of-packed-member -Wno-error=address-of-packed-member -Wno-error=unused-but-set-variable -Wno-error=default-const-init-var-unsafe"
  fi
  case "$key" in
    eva|video|rmnet_*|audio_core|spu|securemsm|stm_nfc|stm_st54se|bt)
      kcflags="$kcflags -Wno-missing-prototypes -Wno-error=missing-prototypes" ;;
  esac
  echo "=== building OOT module: $key ($moddir) ==="
  args=("${COMMON_ARGS[@]}" M="$moddir" $vars KCFLAGS="$kcflags")
  [ -n "$sym" ] && args+=("$sym")
  make -C "$KSRC" "${args[@]}" -j"$JOBS" modules
  # stage artifacts
  while IFS= read -r ko; do
    if [ "$key" = "mitee_recon" ] && [ "$(basename "$ko")" != "mitee_dlkm.ko" ]; then
      continue
    fi
    rel=${ko#"$moddir"/}
    mkdir -p "$STAGE/$key/$(dirname "$rel")"
    cp -f "$ko" "$STAGE/$key/$rel"
    echo "  staged: $STAGE/$key/$rel"
  done < <(find "$moddir" -name '*.ko' -type f | sort)
  if [ -f "$moddir/Module.symvers" ]; then
    cp -f "$moddir/Module.symvers" "$STAGE/$key/Module.symvers"
  fi
done
echo "=== OOT build complete: $(find "$STAGE" -name '*.ko' | wc -l) .ko staged in $STAGE ==="
