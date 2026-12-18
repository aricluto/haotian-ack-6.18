#!/bin/bash
# ACK 7.3.2 vendor-overlay build script (haotian / SM8750)
set -e
export PATH=/home/aric/h17/neoteric/prebuilts/clang/host/linux-x86/clang-r596125/bin:$PATH
export KCFLAGS=-Wno-missing-prototypes

SRC=/home/aric/h17/gki-7.3/kernel-7.3
OUT=/home/aric/h17/gki-7.3/out-overlay
CFG=/home/aric/h17/gki-7.3/overlay.config
JOBS=${JOBS:-12}

make -C $SRC ARCH=arm64 O=$OUT LLVM=1 LLVM_IAS=1 KCONFIG_CONFIG=$CFG -j$JOBS Image
make -C $SRC ARCH=arm64 O=$OUT LLVM=1 LLVM_IAS=1 KCONFIG_CONFIG=$CFG -j$JOBS modules
echo "Image: $OUT/arch/arm64/boot/Image"
