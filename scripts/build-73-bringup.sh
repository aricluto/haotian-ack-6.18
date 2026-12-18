#!/bin/bash
# ACK (6.18 / 7.3) haotian (SM8750) Option A bring-up baseline build script.
# Always generates config from pristine gki_defconfig + controlled fragments.
# Select kernel line with --kernel {7.3,6.18} or KVER= (default: 7.3).
set -euo pipefail

ROOT=/home/aric/h17/gki-7.3
KVER=${KVER:-7.3}
while [ $# -gt 0 ]; do
  case "$1" in
    --kernel)
      KVER=$2; shift 2 ;;
    --kernel=*)
      KVER=${1#*=}; shift ;;
    -h|--help)
      echo "usage: $0 [--kernel {7.3,6.18}]  (env: KVER, OUT, JOBS, SKIP_CONFIG)"; exit 0 ;;
    *)
      echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

case "$KVER" in
  7.3)
    SRC=$ROOT/kernel-7.3
    OUT=${OUT:-$ROOT/out-gki-bringup} ;;
  6.18)
    SRC=$ROOT/kernel-6.18
    OUT=${OUT:-$ROOT/out-gki-bringup-618} ;;
  *)
    echo "unsupported kernel line: $KVER (expected 7.3 or 6.18)" >&2; exit 2 ;;
esac
CLANG_BIN=/home/aric/h17/neoteric/prebuilts/clang/host/linux-x86/clang-r596125/bin
JOBS=${JOBS:-12}

export PATH="$CLANG_BIN:$PATH"
export CCACHE_DIR=${CCACHE_DIR:-$ROOT/ccache}

if [ "${SKIP_CONFIG:-0}" != "1" ]; then
  python3 "$ROOT/scripts/gen-config-73.py" --kernel "$KVER" --out "$OUT"
fi

MAKE_ARGS=(-C "$SRC" ARCH=arm64 O="$OUT" LLVM=1 LLVM_IAS=1 -j"$JOBS")
if command -v ccache >/dev/null 2>&1; then
  MAKE_ARGS+=(CC="ccache clang")
fi

echo "=== Building Image ($OUT) ==="
make "${MAKE_ARGS[@]}" Image
echo "=== Building modules ($OUT) ==="
make "${MAKE_ARGS[@]}" modules
echo "=== Build complete ==="
ls -l "$OUT/arch/arm64/boot/Image"
echo "KO count: $(find "$OUT" -name '*.ko' | wc -l)"
