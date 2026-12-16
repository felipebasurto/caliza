#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build the host renderer against the same source tree used by the PS4 build.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src="${PGS_SRC:-$HOME/ps4-build-work/caliza-lab-tools/pgs-6673f9e}"
out="${CALIZA_PS4_HOST_OUT:-$HOME/ps4-build-work/caliza-shad-game}"
mkdir -p "$out"
build=$(mktemp -d "$out/build-pgs.XXXXXX")
trap 'rm -rf "$build"' EXIT
# The official macOS shadPS4 0.21 Vulkan loader and ICD are x86_64.
cmake -S "$here/tests/shad-pgs" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES=x86_64 -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DPGS_SRC="$src"
nice -n 10 cmake --build "$build" --target pgs-host -j"${JOBS:-3}"
mv "$build/pgs-host" "$out/pgs-host"
