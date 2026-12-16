#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the BIOS-free Caliza EE test guest under shadPS4. No console access."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import struct
import subprocess
import tempfile

HOME = Path.home() / "ps4-build-work/caliza-shad-test"
INSTRUCTIONS = (2 + 11 * 64 * 64) * 32
EXPECTED = bytes(c for y in range(64) for x in range(64) for c in (4*x, 4*y, 4*(x ^ y), 0))


def program():
    """A fixed ELF32/MIPS workload. No BIOS, branch scheduler or system calls."""
    words = [0x3c090004, 0x24080000]  # lui t1,4 (output address), addiu t0,zero,0 (index)
    for i in range(64 * 64):
        words.extend((
            0x00085182,  # srl t2,t0,6
            0x01485826,  # xor t3,t2,t0
            0x316b003f,  # andi t3,t3,63
            0x000b5c80,  # sll t3,t3,18
            0x000a5280,  # sll t2,t2,10
            0x310c003f,  # andi t4,t0,63
            0x000c6080,  # sll t4,t4,2
            0x016a5825,  # or t3,t3,t2
            0x016c5825,  # or t3,t3,t4
            0xad2b0000 | (4 * i),  # sw t3,offset(t1)
            0x25080001,  # addiu t0,t0,1
        ))
    text = struct.pack(f"<{len(words)}I", *words)
    entry = 0x10000
    header = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01", 2, 8, 1, entry, 52, 0,
                         0x20924001, 52, 32, 1, 0, 0, 0)
    segment = struct.pack("<8I", 1, 4096, entry, entry, len(text), len(text), 5, 4096)
    return (header + segment).ljust(4096, b"\0") + text


def validate(output, pixels, code):
    if code or b"<Critical>" in output or output.count(b"[caliza-ee] begin") != 1 or output.count(b"[caliza-ee] complete") != 1:
        raise ValueError(f"incomplete guest run (exit {code})")
    if output.count(b"[caliza-ee] ELF entry=00010000 words=45058 crc=7ef7047d") != 1:
        raise ValueError("the guest did not load the expected test ELF")
    samples = re.findall(rb"\[caliza-ee\] sample=(\d+) instructions=(\d+) us=(\d+)", output)
    if len(samples) != 6 or any(int(i) != idx or int(n) != INSTRUCTIONS or not int(us)
                                for idx, (i, n, us) in enumerate(samples)):
        raise ValueError("wrong instruction count or missing samples")
    if pixels != EXPECTED:
        raise ValueError("EE memory differs from the reference")
    times = [int(s[2]) for s in samples]
    return dict(us=times, median_us=statistics.median(times[1:]), rgba_sha256=hashlib.sha256(pixels).hexdigest())


def run(exe, guest, user_root, output, timeout):
    data = output / "data"
    data.mkdir(parents=True)
    log = output / "shad.log"
    with log.open("wb") as stream:
        process = subprocess.run([exe, "-g", guest, "-f", "false", "--mount", data, "/data"],
                                 cwd=user_root, env=dict(os.environ, HOME=str(user_root)),
                                 stdout=stream, stderr=subprocess.STDOUT, timeout=timeout)
    frame = data / "caliza/ee.rgba"
    return validate(log.read_bytes(), frame.read_bytes() if frame.is_file() else b"", process.returncode)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--shad", type=Path, default=HOME / "v0.21.0/shadps4")
    parser.add_argument("--guest", type=Path, default=HOME / "ee-test/eboot.bin")
    parser.add_argument("--before", type=Path, help="another trusted shad-test build for a paired comparison")
    parser.add_argument("--runs", type=int, default=1, help="processes per build")
    parser.add_argument("--timeout", type=int, default=90)
    parser.add_argument("--out", type=Path, default=HOME / "runs")
    args = parser.parse_args()
    if not 1 <= args.runs <= 20 or not 1 <= args.timeout <= 300:
        parser.error("runs must be 1..20 and timeout 1..300 seconds")
    os.umask(0o077)
    exe = args.shad.resolve(strict=True)
    args.out.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(dir=args.out.resolve(), prefix="ee-"))
    print(folder, flush=True)
    builds = {"before": args.before, "after": args.guest} if args.before else {"guest": args.guest}
    elf = program()
    summary = dict(instructions_per_sample=INSTRUCTIONS, shad_sha256=hashlib.sha256(exe.read_bytes()).hexdigest(),
                   elf_sha256=hashlib.sha256(elf).hexdigest(),
                   builds={}, results=[])
    # Copy only the test program. A console stage can contain startup modules
    # incompatible with shadPS4. Never change its contents or a user's profile.
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp).resolve()
        # 0.21 asks about save migration when creating the first user's
        # directories, even in a brand new empty portable profile.
        for sub in ("savedata", "trophy", "inputs"):
            (root / "user/home/1000" / sub).mkdir(parents=True)
        for name, path in builds.items():
            dest = root / name
            dest.mkdir()
            (dest / "pattern.elf").write_bytes(elf)
            guest = dest / "eboot.bin"
            shutil.copyfile(path, guest)
            data = guest.read_bytes()
            if b"[caliza-ee] begin" not in data:
                raise ValueError("use a shad-test eboot")
            summary["builds"][name] = hashlib.sha256(data).hexdigest()
        for i in range(args.runs):
            for name in (list(reversed(builds)) if i % 2 else builds):
                result = run(exe, root/name/"eboot.bin", root, folder/f"{i:02}-{name}", args.timeout)
                summary["results"].append(dict(build=name, run=i, **result))
                print(i, name, result["median_us"], "us", flush=True)
    summary["median_us"] = {name: statistics.median(r["median_us"] for r in summary["results"] if r["build"] == name)
                            for name in builds}
    (folder / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print("EE interpreter output verified", summary["median_us"])


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        raise SystemExit(f"Caliza EE test failed: {error}")
