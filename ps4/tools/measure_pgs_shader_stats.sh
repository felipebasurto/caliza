#!/usr/bin/env bash
# measure_pgs_shader_stats.sh — static RADV/ACO measurements for parallel-gs compute shaders.
# Runs inside the caliza-dev drm-shim harness for BONAIRE/GFX7. This measures register pressure,
# theoretical occupancy, spills, instruction mix and memory-op counts; it does not measure PS4 GPU time.
#
# Usage: bash ps4/tools/measure_pgs_shader_stats.sh [host-output-dir]

set -euo pipefail

CONTAINER="${CALIZA_CONTAINER:-caliza-dev}"
PGS_CONT="${PGS_SRC:-/work/ideas/parallel-gs}"
ISA_CONT="${ISA_CONT:-/work/ideas/isa}"
OUT_CONT="${OUT_CONT:-/tmp/pgs-shader-stats}"
HOST_OUT="${1:-}"

echo "[pgs-stats] container=$CONTAINER out=$OUT_CONT"

docker exec -i "$CONTAINER" sh -s -- "$PGS_CONT" "$ISA_CONT" "$OUT_CONT" <<'OUTER_SH'
set -eu
PGS="$1"
ISA="$2"
OUT="$3"
SHIM=/root/mesa-host/build/src/amd/drm-shim/libamdgpu_noop_drm_shim.so
ICD=/root/mesa-host/icd.json

for f in "$SHIM" "$ICD" "$ISA/dumpisa" "$PGS/gs/shaders/slangmosh.hpp"; do
  [ -e "$f" ] || { echo "[pgs-stats] MISSING: $f"; exit 2; }
done

rm -rf "$OUT"
mkdir -p "$OUT/spv" "$OUT/spec" "$OUT/log"
cd "$OUT"
python3 "$ISA/extract.py" "$PGS/gs/shaders/slangmosh.hpp" > extract.log 2>&1

# Representative specialization matrix. The supersampling rate is a specialization constant,
# not a separate SPIR-V binary. Formats cover common 3D (CT32+Z24), no-depth and CT24+Z24.
python3 - <<'PY'
import os
out = os.getcwd()
PSMCT32 = 0x00
PSMCT24 = 0x01
PSMZ24 = 0x31
NO_DEPTH = 0xffffffff
FLAG_FEEDBACK = 1 << 0
FLAG_SUPER_SAMPLE_REFERENCE = 1 << 4
FLAG_FEEDBACK_DEPTH = 1 << 5
variants = {
    "x1": (0, 0),
    "x2_ordered": (1, 0),
    "x4": (1, 1),
    "x4_ordered": (0, 2),
    "x8": (1, 2),
    "x16": (2, 2),
    "x16_sparse": (1, 3),
}
formats = {
    "ct32_z24": (PSMCT32, PSMZ24),
    "ct32_nodepth": (PSMCT32, NO_DEPTH),
    "ct24_z24": (PSMCT24, PSMZ24),
}
programs = ["ubershader_0_0", "ubershader_0_1", "ubershader_1_0", "ubershader_1_1"]
for prog in programs:
    feedback_color = prog.startswith("ubershader_1")
    feedback_depth = prog.endswith("_1")
    for ssaa, (sx, sy) in variants.items():
        for fmt, (fb, zb) in formats.items():
            flags = 0
            if sy:
                flags |= FLAG_SUPER_SAMPLE_REFERENCE
            if feedback_color:
                flags |= FLAG_FEEDBACK
            if feedback_depth:
                flags |= FLAG_FEEDBACK_DEPTH
            values = {
                0: sx,
                1: sy,
                2: fb,
                3: zb,
                4: 4 * 1024 * 1024 - 1,
                5: flags,
                6: 0,
                7: 0,
            }
            name = f"{prog}__{ssaa}__{fmt}"
            with open(os.path.join(out, "spec", name + ".spec"), "w") as f:
                for key, value in values.items():
                    f.write(f"{key} {value & 0xffffffff}\n")
            if ssaa == "x1":
                # A single-rate pass inside an SSAA mode still needs reference writes; the
                # global-X1 pipeline above does not. Measure both because both exist at runtime.
                values[5] |= FLAG_SUPER_SAMPLE_REFERENCE
                with open(os.path.join(out, "spec", name + "_demoted.spec"), "w") as f:
                    for key, value in values.items():
                        f.write(f"{key} {value & 0xffffffff}\n")
PY

export LD_PRELOAD="$SHIM" AMDGPU_GPU_ID=bonaire VK_ICD_FILENAMES="$ICD" RADV_DEBUG=cs,asm,ir,shaderstats,nocache
fail=0
for spv in spv/*.program.spv; do
  name=$(basename "$spv" .program.spv)
  if ! python3 "$ISA/mklayout.py" "$spv" > "spv/$name.program.layout" 2>"spv/$name.layout.err"; then
    echo "[pgs-stats] layout FAIL: $name"
    fail=1
    continue
  fi
  "$ISA/dumpisa" "$spv" "spv/$name.program.layout" > "log/${name}__default.log" 2>&1 || fail=1
  case "$name" in
    ubershader_*)
      for spec in spec/${name}__*.spec; do
        [ -e "$spec" ] || continue
        row=$(basename "$spec" .spec)
        "$ISA/dumpisa" "$spv" "spv/$name.program.layout" "$spec" > "log/$row.log" 2>&1 || fail=1
      done
      ;;
  esac
done

python3 - <<'PY'
import csv
import glob
import os
import re

STAT_KEYS = [
    "Driver pipeline hash", "SGPRs", "VGPRs", "Spilled SGPRs", "Spilled VGPRs",
    "Code size", "LDS size", "Scratch size", "Subgroups per SIMD", "Instructions",
    "Copies", "Branches", "Latency", "Inverse Throughput", "VMEM Clause", "SMEM Clause",
    "Pre-Sched SGPRs", "Pre-Sched VGPRs", "VALU", "SALU", "VMEM", "SMEM", "VOPD",
]

def parse_stats(text):
    out = {}
    for key in STAT_KEYS:
        m = re.search(r"^" + re.escape(key) + r": ([0-9]+)$", text, re.M)
        if m:
            out[key] = int(m.group(1))
    return out

def count_ir(text):
    marker = "After lowering to hw instructions:"
    if marker in text:
        text = text.split(marker, 1)[1]
    return {
        "mubuf_ops": len(re.findall(r"(?m)^\s+(?:\S+: .*= )?(?:s_)?buffer_(?:load|store|atomic)[a-z0-9_]*", text)),
        "image_ops": len(re.findall(r"(?m)^\s+(?:\S+: .*= )?image_(?:load|store|atomic)[a-z0-9_]*", text)),
        "flat_class_ops": len(re.findall(r"(?m)^\s+(?:\S+: .*= )?(?:flat|global|scratch)_[a-z0-9_]+", text)),
        "b64_alu_ops": len(re.findall(r"(?m)^\s+(?:\S+: .*= )?[vs]_[a-z0-9_]*b64\b", text)),
        "spill_ir_ops": len(re.findall(r"(?m)^\s+(?:\S+: .*= )?p_(?:spill|unspill)\b", text)),
    }

rows = []
for fn in sorted(glob.glob("log/*.log")):
    text = open(fn, errors="ignore").read()
    row = {"pipeline": os.path.basename(fn)[:-4]}
    row.update(parse_stats(text))
    row.update(count_ir(text))
    row["compile_ok"] = "pipeline ok" in text
    rows.append(row)

fields = ["pipeline", "compile_ok"] + STAT_KEYS + [
    "mubuf_ops", "image_ops", "flat_class_ops", "b64_alu_ops", "spill_ir_ops"
]
with open("shader_stats.csv", "w", newline="") as f:
    writer = csv.DictWriter(f, fields)
    writer.writeheader()
    writer.writerows(rows)

print("pipeline sgpr vgpr spill_s spill_v waves lds scratch instr valu salu vmem smem mubuf image b64 flat")
for row in rows:
    print("{} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}".format(
        row["pipeline"], row.get("SGPRs", -1), row.get("VGPRs", -1),
        row.get("Spilled SGPRs", -1), row.get("Spilled VGPRs", -1),
        row.get("Subgroups per SIMD", -1), row.get("LDS size", -1), row.get("Scratch size", -1),
        row.get("Instructions", -1), row.get("VALU", -1), row.get("SALU", -1),
        row.get("VMEM", -1), row.get("SMEM", -1), row.get("mubuf_ops", -1),
        row.get("image_ops", -1), row.get("b64_alu_ops", -1), row.get("flat_class_ops", -1)))
PY

exit "$fail"
OUTER_SH

if [ -n "$HOST_OUT" ]; then
  mkdir -p "$HOST_OUT"
  docker cp "$CONTAINER:$OUT_CONT/shader_stats.csv" "$HOST_OUT/" >/dev/null 2>&1 || true
  rm -rf "$HOST_OUT/log"
  docker cp "$CONTAINER:$OUT_CONT/log" "$HOST_OUT/" >/dev/null 2>&1 || true
  echo "[pgs-stats] copied CSV and logs to $HOST_OUT"
fi
