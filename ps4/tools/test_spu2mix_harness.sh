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

"$WORK/spu2mix_harness" > "$WORK/result.raw"
sed -E 's/ns_per_sample=[0-9.]+/ns_per_sample=omitted/' "$WORK/result.raw" > "$WORK/result.txt"
cat "$WORK/result.txt"


# Mutation sensitivity: removing the emulated input-DMA MADR advance must change the
# state hash. This keeps the golden from passing a mixer regression that is invisible
# to audio samples but observable to games polling DMA progress.
python3 - <<'PYMUT'
from pathlib import Path
src = Path('pcsx2/SPU2/ReadInput.cpp').read_text()
needle = '\t\tMADR += amount;\n'
mutated = src.replace(needle, '')
if mutated == src or src.count(needle) != 2:
    raise SystemExit('could not create expected two-site MADR mutation')
Path('/tmp/spu2mix-harness-build/ReadInput-mutated.cpp').write_text(mutated)
PYMUT
g++ $CXXFLAGS -Ipcsx2/SPU2 -c "$WORK/ReadInput-mutated.cpp" -o "$WORK/ReadInput-mutated.o"
g++ -Wl,--gc-sections "$WORK/harness.o" "$WORK/Mixer.o" "$WORK/Reverb.o" "$WORK/ReverbResample.o" "$WORK/ADSR.o" "$WORK/ReadInput-mutated.o" -o "$WORK/spu2mix_harness_madr_mutant"
set +e
"$WORK/spu2mix_harness_madr_mutant" > "$WORK/mutant.raw" 2> "$WORK/mutant.err"
mutant_rc=$?
set -e
if [ "$mutant_rc" != 0 ]; then
  echo "[spu2-harness] MADR mutation detected through mutant crash/abort (rc=$mutant_rc)"
else
  sed -E 's/ns_per_sample=[0-9.]+/ns_per_sample=omitted/' "$WORK/mutant.raw" > "$WORK/mutant.txt"
  if cmp -s "$WORK/result.txt" "$WORK/mutant.txt"; then
    echo "[spu2-harness] FAIL: removing input-DMA MADR advancement does not change the hash"
    exit 1
  fi
  echo "[spu2-harness] MADR mutation detected"
fi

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
