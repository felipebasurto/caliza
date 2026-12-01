#!/usr/bin/env bash
# test_spu2mix_harness.sh — builds and runs the deterministic x86/SSE SPU2 mixer harness
# inside caliza-dev. The harness executes the real Mixer/Reverb/ReverbResample/ADSR/ReadInput
# sources outside the emulator and validates combined output+state hashes.
#
# Usage: bash ps4/tools/test_spu2mix_harness.sh
#        UPDATE_GOLDENS=1 bash ps4/tools/test_spu2mix_harness.sh
#        bash ps4/tools/test_spu2mix_harness.sh bench

set -euo pipefail

CONTAINER="${CALIZA_CONTAINER:-caliza-dev}"
SRC_CONT="${CALIZA_SRC_CONT:-/work/ideas/wt}"
MODE="${1:-check}"
GOLDEN="$SRC_CONT/ps4/tools/spu2mix_harness.golden"

echo "[spu2-harness] container=$CONTAINER src=$SRC_CONT mode=$MODE"

docker exec -i -e UPDATE_GOLDENS="${UPDATE_GOLDENS:-0}" -e MODE="$MODE" -e GOLDEN="$GOLDEN" "$CONTAINER" sh -s -- "$SRC_CONT" <<'OUTER_SH'
set -eu
SRC="$1"
WORK=/tmp/spu2mix-harness-build
rm -rf "$WORK"
mkdir -p "$WORK"
cd "$SRC"

CXXFLAGS="-std=c++20 -O2 -msse4.1 -w -ffunction-sections -fdata-sections -I. -Ipcsx2 -I3rdparty/fmt/include -I3rdparty/fast_float/include"
for f in Mixer Reverb ReverbResample ADSR ReadInput; do
  g++ $CXXFLAGS -c "pcsx2/SPU2/$f.cpp" -o "$WORK/$f.o"
done
g++ $CXXFLAGS -c ps4/tools/spu2mix_harness.cpp -o "$WORK/harness.o"
g++ -Wl,--gc-sections "$WORK/harness.o" "$WORK/Mixer.o" "$WORK/Reverb.o" "$WORK/ReverbResample.o" "$WORK/ADSR.o" "$WORK/ReadInput.o" -o "$WORK/spu2mix_harness"

if [ "$MODE" = bench ]; then
  exec "$WORK/spu2mix_harness" bench
fi

"$WORK/spu2mix_harness" | sed -E 's/ns_per_sample=[0-9.]+/ns_per_sample=omitted/' > "$WORK/result.txt"
cat "$WORK/result.txt"

if [ "${UPDATE_GOLDENS:-0}" = 1 ]; then
  cp "$WORK/result.txt" "$GOLDEN"
  echo "[spu2-harness] goldens updated: $GOLDEN"
  exit 0
fi

if [ ! -f "$GOLDEN" ]; then
  echo "[spu2-harness] MISSING golden: $GOLDEN"
  exit 2
fi
if ! diff -u "$GOLDEN" "$WORK/result.txt"; then
  echo "[spu2-harness] FAIL: mixer output/state differs"
  exit 1
fi
echo "[spu2-harness] PASS: output and mixer state are bit-exact"
OUTER_SH
