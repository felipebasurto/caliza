#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read llvm-objdump -d --demangle --no-show-raw-insn --x86-asm-syntax=intel output on stdin."""
from collections import Counter
import csv
import re
import sys

targets = ("isa_native::spu2Mix()", "_cpuEventTest_Shared()", "void vifTransferLoop<1>(",
           "VU_Thread::VifUnpackWhole(", "Gif_Path::CopyGSPacketData(", "Gif_Unit::Execute(",
           "V_Core::DoReverb(", "vifMFIFOInterrupt()", "Gif_Path::ExecuteGSPacket(",
           "soundtouch::TDStretchSSE::calcCrossCorr(", "isa_native::IPUWorker()")
counts = {name: Counter() for name in targets}
current = None
for line in sys.stdin:
    if line.startswith("0") and line.endswith(">:\n"):
        label = line.partition("<")[2][:-3]
        current = next((name for name in targets if label.startswith(name)), None)
    elif current:
        match = re.match(r"\s+[0-9a-f]+:\s+(\w+)\s*(.*)", line)
        if not match:
            continue
        op, operands = match.groups()
        data = counts[current]
        data["instructions"] += 1
        data["conditional"] += op.startswith("j") and op != "jmp"
        data["calls"] += op == "call"
        data["div"] += op in ("idiv", "div")
        data["lock"] += op == "lock"
        data["stack_memory"] += bool(re.search(r"\[(?:rsp|rbp)\b", operands))
        data["vector_register"] += bool(re.search(r"\b[xyz]mm[0-9]+\b", operands))
writer = csv.writer(sys.stdout, lineterminator="\n")
keys = ["instructions", "conditional", "calls", "div", "lock", "stack_memory", "vector_register"]
writer.writerow(["symbol_prefix", *keys])
for target, data in counts.items():
    writer.writerow([target, *(data[k] for k in keys)])
if any(not c for c in counts.values()):
    sys.exit("Missing symbols. Check for stripping, inlining or a changed build.")
