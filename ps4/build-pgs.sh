#!/bin/bash
# PCSX2 PS4 port (AI-assisted): builds paraLLEl-GS (Arntzen-Software/parallel-gs, LGPL-3.0+, the PS2 GS in Vulkan
# compute) and the parts of Granite it uses as PS4 static libraries, with CEMUPS4's dependency toolchain. The eboot
# links them when Makefile.ps4 is run with PGS=1 (build-ps4.sh does that when this script has run). Run it in WSL.
# Needs proper testing on the console.
#
#   ps4/build-pgs.sh            configure + build into ~/pcsx2ps4-build/pgs
#
# PGS_SRC is the paraLLEl-GS checkout with its Granite submodule (git clone --recursive).
set -euo pipefail

PGS_SRC=${PGS_SRC:-$(cd "$(dirname "$0")/../.." && pwd)/parallel-gs}   # default: next to this repository
DEPS=${PS4DEPS:-$HOME/pcsx2ps4-build/deps}
SRC=$DEPS/parallel-gs
BUILD=${PGS_BUILD:-$HOME/pcsx2ps4-build/pgs}
TOOLCHAIN=${TOOLCHAIN:-$HOME/cemups4/toolchain/ps4-deps.cmake}

mkdir -p "$DEPS" "$BUILD"
# A copy on the Linux side: the build reads thousands of headers, slow over /mnt.
if command -v rsync >/dev/null 2>&1; then
  rsync -a --delete --exclude .git "$PGS_SRC"/ "$SRC"/
else
  rm -rf "$SRC" && mkdir -p "$SRC"
  tar -C "$PGS_SRC" --exclude=.git -cf - . | tar -C "$SRC" -xf -
fi

gen="Unix Makefiles"
if command -v ninja >/dev/null 2>&1; then
  gen="Ninja"
fi

cmake_extra=()
if [ "${USE_CCACHE:-1}" != 0 ] && command -v ccache >/dev/null 2>&1; then
  cmake_extra+=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
fi

cmake -S "$SRC" -B "$BUILD" -G "$gen" \
  -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
  -DCMAKE_BUILD_TYPE=Release \
  -DPARALLEL_GS_STANDALONE=ON \
  -DGRANITE_RENDERDOC_CAPTURE=OFF \
  -DGRANITE_TOOLS=OFF \
  -DGRANITE_INSTALL_TARGETS=OFF \
  -DGRANITE_VULKAN_DXGI_INTEROP=OFF \
  -DCMAKE_C_FLAGS_RELEASE="${PGS_OPTLEVEL:--O2} -DNDEBUG" \
  -DCMAKE_CXX_FLAGS_RELEASE="${PGS_OPTLEVEL:--O2} -DNDEBUG" \
  "${cmake_extra[@]}"

cmake --build "$BUILD" --target parallel-gs -j"${JOBS:-$(nproc)}"

# The static libraries the eboot needs, in link order.
find "$BUILD" -name 'libparallel-gs.a' -o -name 'libgranite-vulkan.a' -o -name 'libgranite-math.a' \
  -o -name 'libgranite-util.a' -o -name 'libgranite-volk.a' -o -name 'libgranite-application-global-interface.a' \
  | sort > "$BUILD/libs.txt"
cat "$BUILD/libs.txt"
