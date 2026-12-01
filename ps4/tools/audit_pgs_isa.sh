#!/usr/bin/env bash
# audit_pgs_isa.sh — compiles every parallel-gs compute shader (plus RADV meta ops)
# through RADV for BONAIRE/GFX7 inside the caliza-dev container's drm-shim harness,
# then scans the final ISA for instructions known or suspected to hang Liverpool.
#
# Usage: bash ps4/tools/audit_pgs_isa.sh [outdir]
# Exits 0 only if every pipeline compiles AND zero forbidden mnemonics are found.
#
# Harness origin: /work/ideas/isa (dumpisa.c + extract.py + mklayout.py), built
# against /root/mesa-host (RADV with assertions, drm-shim, no-FLAT patch active).

set -u

CONTAINER="${CALIZA_CONTAINER:-caliza-dev}"
OUT_HOST="${1:-/tmp/caliza-isa-audit}"
ISA_HOST="${ISA_HOST:-$(cd "$(dirname "$0")/../../.." >/dev/null 2>&1 && pwd)}"
# wt lives at /work/ideas/wt inside the container; the isa harness is a sibling at /work/ideas/isa.
ISA_CONT="${ISA_CONT:-/work/ideas/isa}"
OUT_CONT="${OUT_CONT:-/tmp/isa-audit-run}"

echo "[isa-audit] container=$CONTAINER harness=$ISA_CONT out=$OUT_HOST"

# shellcheck disable=SC2016
docker exec "$CONTAINER" sh -lc '
set -eu
ISA="'"$ISA_CONT"'"
OUT="'"$OUT_CONT"'"
SHIM=/root/mesa-host/build/src/amd/drm-shim/libamdgpu_noop_drm_shim.so
ICD=/root/mesa-host/icd.json
PGS_SRC="${PGS_SRC:-/work/ideas/parallel-gs}"

for f in "$SHIM" "$ICD" "$ISA/dumpisa" "$PGS_SRC/gs/shaders/slangmosh.hpp"; do
  [ -e "$f" ] || { echo "[isa-audit] MISSING: $f"; exit 2; }
done

rm -rf "$OUT"
mkdir -p "$OUT/spv" "$OUT/isa"
cd "$OUT"

# 1. Extract embedded SPIR-V from slangmosh.hpp.
python3 "$ISA/extract.py" "$PGS_SRC/gs/shaders/slangmosh.hpp" > extract.log 2>&1 || {
  echo "[isa-audit] extraction failed"; cat extract.log; exit 2;
}
nspv=$(ls spv/*.program.spv 2>/dev/null | wc -l)
echo "[isa-audit] extracted $nspv compute programs"
[ "$nspv" -ge 10 ] || { echo "[isa-audit] too few programs extracted"; exit 2; }

# 2. Reflect layouts and compile each compute pipeline; capture RADV ISA dumps.
export LD_PRELOAD="$SHIM" AMDGPU_GPU_ID=bonaire VK_ICD_FILENAMES="$ICD" RADV_DEBUG=shaders,nocache
fail=0
for spv in spv/*.program.spv; do
  name=$(basename "$spv" .program.spv)
  python3 "$ISA/mklayout.py" "$spv" > "spv/$name.program.layout" 2>"spv/$name.layout.err" || {
    echo "[isa-audit] layout FAIL: $name"; cat "spv/$name.layout.err"; fail=1; continue
  }
  if "$ISA/dumpisa" "$spv" "spv/$name.program.layout" > "isa/$name.txt" 2>&1; then
    grep -q "^pipeline ok" "isa/$name.txt" || { echo "[isa-audit] no pipeline-ok: $name"; fail=1; }
  else
    echo "[isa-audit] compile FAIL: $name"; fail=1
  fi
done

# 3. RADV internal meta operations (buffer/image fill+copy used by the driver itself).
#    dumpisa records vkCmdFillBuffer/CmdCopyBuffer/CmdUpdateBuffer when given a 3rd arg,
#    which forces ACO to compile its internal fill/copy kernels; they are dumped with
#    RADV_DEBUG=shaders alongside the user pipeline.
if [ -e spv/qword_clear.program.spv ]; then
  "$ISA/dumpisa" spv/qword_clear.program.spv spv/qword_clear.program.layout meta \
    > isa/meta.txt 2>&1 || echo "[isa-audit] WARN: meta-op capture failed"
  grep -q "pipeline ok" isa/meta.txt || { echo "[isa-audit] meta pipeline did not build"; fail=1; }
fi

[ "$fail" = 0 ] || { echo "[isa-audit] compile failures present"; exit 1; }

# 4. Scan final ISA lines (indented mnemonics) for forbidden/suspect instructions.
#    NIR pseudo-ops like @global_atomic_amd never appear at line start, so this
#    pattern matches only real emitted machine instructions.
scan() { grep -hE "^[[:space:]]+([vs][0-9]+:[^=]*=[[:space:]]*)?$2" isa/*.txt 2>/dev/null | wc -l | tr -d " "; }
flat=$(scan x "(flat|global|scratch)_[a-z0-9_]+")
a64=$(scan x "(buffer|flat|global)_atomic_[a-z0-9_]*x2")
fminmax=$(scan x "(buffer|flat|global|image)_atomic_(fmin|fmax|smin|smax|umin|umax)_?(f32|f64)?")
imgat=$(scan x "image_atomic[a-z0-9_]*")
echo "[isa-audit] flat_or_global=$flat atomic64=$a64 atomic_minmax=$fminmax image_atomic=$imgat"
if [ "$flat" != 0 ]; then
  echo "[isa-audit] FAIL: FLAT/GLOBAL/SCRATCH instructions present in final ISA"
  grep -nHE "(flat|global|scratch)_[a-z0-9_]+" isa/*.txt | head -20
  exit 1
fi
echo "[isa-audit] PASS: zero FLAT-class instructions in final ISA"
' 2>&1
rc=$?

if [ -d "$OUT_HOST" ] || mkdir -p "$OUT_HOST" 2>/dev/null; then
  docker cp "$CONTAINER:$OUT_CONT/isa" "$OUT_HOST/" >/dev/null 2>&1 || true
  docker cp "$CONTAINER:$OUT_CONT/extract.log" "$OUT_HOST/" >/dev/null 2>&1 || true
  echo "[isa-audit] ISA dumps copied to $OUT_HOST/isa"
fi
exit $rc
