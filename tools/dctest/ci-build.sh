#!/bin/bash
# Builds KallistiOS, dctest.elf and dccheck.elf. Meant to run inside the KOS toolchain image
# (pcercuei/dreamcast-toolchain:stable), the way the workflow does:
#   tools/dctest/ci-build.sh <KallistiOS checkout> <output dir> <version string>
set -euo pipefail
kos=$(realpath "$1"); out=$(realpath -m "$2"); ver=${3:-dev}
here=$(dirname "$(realpath "$0")")
cd "$kos"
cp doc/environ.sh.sample environ.sh
sed -i "s|^export KOS_BASE=.*|export KOS_BASE=\"$kos\"|" environ.sh
set +u; . ./environ.sh; set -u
make -j"$(nproc)"
cd "$here"
make clean
make DT_BUILD="$ver"
mkdir -p "$out"
cp dctest.elf "$out/dctest-$ver.elf"
# dccheck (the stand-alone test of a DC-PicoLink): same KOS, with libppp and libkosfat
cd "$here/../dccheck"
make clean
make DCC_BUILD="$ver"
cp dccheck.elf "$out/dccheck-$ver.elf"
# the raw program (loaded at 0x8c010000): dccheck fetches newer ones of itself through the box over the W5500
"${KOS_OBJCOPY:-sh-elf-objcopy}" -O binary dccheck.elf "$out/dccheck-$ver.bin"
ls -l "$out"
