#!/bin/sh
# audiotest.sh -- builds and runs audiotest.c under qemu-arm (QEMU_LD_PREFIX: an ARM hard-float root)
cd "$(dirname "$0")/../../.." || exit 1
o=${OUT:-build/arm/audiotest}; mkdir -p "$(dirname "$o")"
python3 -m ziglang cc -target arm-linux-gnueabihf.2.29 -mcpu=cortex_a7 -O2 -fwrapv -fno-strict-aliasing -mfloat-abi=hard -mfpu=neon-vfpv4 -w -IPlatform/arm tools/arm/test/audiotest.c Platform/arm/audio_arm.c linux/audio_hle.c -o "$o" && qemu-arm "$o" ${1:-3000}
