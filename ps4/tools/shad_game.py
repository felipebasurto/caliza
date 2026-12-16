#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Boot a local PS2 disc with Caliza's dedicated shadPS4 guest."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib

BUILD = Path.home() / "ps4-build-work"
HOME = BUILD / "caliza-shad-game"
RESOURCES = Path(__file__).resolve().parents[2] / "bin/resources"
FORMATS = (".chd", ".iso", ".bin")
BUTTONS = dict(start=8, select=0x100000, up=16, right=32, down=64, left=128,
               l1=1024, r1=2048, triangle=4096, circle=8192, cross=16384, square=32768)
FRAME = re.compile(rb"\[shad-game\] frame=(\d+) width=(\d+) height=(\d+) crc=([0-9a-f]{8}) "
                   rb"vsync=(\d+) shown=(\d+) pad=([0-9a-f]+)")
DISC = re.compile(rb"\[shad-game\] disc=([\w.-]+) crc=([0-9a-f]{8}) elf=(\S+)")


def plan(frames, stride, video, suffix, presses, race, pgs=False):
    if suffix not in FORMATS:
        raise ValueError("use a CHD, ISO or single-track BIN")
    if not 1 <= frames <= 30000 or not 1 <= stride <= frames or (frames + stride - 1) // stride > 300:
        raise ValueError("use 1..30000 frames and a capture interval yielding 1..300 samples")
    events = []
    if race:
        # PGS gets every VSync. SW only counts actual presentations.
        minimum, last, accelerator = (3000, 2070, 2200) if pgs else (2680, 1800, 1960)
        if frames < minimum:
            raise ValueError(f"the Rumble Racing sequence needs at least {minimum} frames")
        events = [(i, i + 11, BUTTONS["cross" if i % 270 else "start"]) for i in range(180, last + 1, 90)]
        events.append((accelerator, frames, BUTTONS["cross"]))
    for item in presses:
        first, last, key = item.split(":")
        if key not in BUTTONS or not 1 <= int(first) <= int(last) <= frames:
            raise ValueError(f"invalid input {item!r}")
        events.append((int(first), int(last), BUTTONS[key]))
    if len(events) > 256:
        raise ValueError("at most 256 button intervals")
    header = f"{frames} {stride} {int(video)} {FORMATS.index(suffix)} {len(events)}\n"
    return header + "".join(f"{a} {b} {mask}\n" for a, b, mask in events) + ("1\n" if pgs else "")


def check_space(folder, extra=0):
    # Leave room for memory cards, the next raw frame and other work on the host.
    if shutil.disk_usage(folder).free < (512 << 20) + extra:
        raise ValueError(f"insufficient free space on {folder} (512 MiB reserve)")


def snapshot(src, dst):
    # A writable private copy also isolates BIOS sidecars. Never hardlink user data.
    if sys.platform == "darwin" and not subprocess.run(
            ["/bin/cp", "-c", src, dst], stderr=subprocess.DEVNULL).returncode:
        return
    check_space(dst.parent, src.stat().st_size)
    shutil.copyfile(src, dst)


def png_chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def capture(raw, out, width, height):
    if not (1 <= width <= 2048 and 1 <= height <= 2048 and raw.stat().st_size == width * height * 4):
        raise ValueError(f"invalid frame size for {raw.name}")
    rgba = raw.read_bytes()
    # GS alpha is not display opacity. Compare visible RGB, including for black-frame detection.
    rgb = bytearray(width * height * 3)
    for channel in range(3):
        rgb[channel::3] = rgba[channel::4]
    varied = rgb != rgb[:3] * (width * height)
    row = width * 3
    scan = b"".join(b"\0" + rgb[i:i+row] for i in range(0, len(rgb), row))
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header) +
           png_chunk(b"IDAT", zlib.compress(scan, 2)) + png_chunk(b"IEND", b""))
    tmp = out.with_suffix(".tmp")
    tmp.write_bytes(png)
    tmp.replace(out)
    return dict(rgb_sha256=hashlib.sha256(rgb).hexdigest(), varied=varied)


def collect(line, data, folder):
    match = FRAME.search(line)
    if not match:
        return None
    n, w, h, crc, vsync, shown, pad = match.groups()
    stem = f"frame-{int(n):06d}"
    raw = data / (stem + ".rgba")
    check_space(folder)
    check_space(data)
    result = capture(raw, folder / (stem + ".png"), int(w), int(h))
    raw.unlink()
    return dict(frame=int(n), width=int(w), height=int(h), crc=crc.decode(), vsync=int(vsync),
                shown=int(shown), pad=int(pad, 16), **result)


def validate(log, code, samples, frames, stride, video, race):
    if code or b"<Critical>" in log or any(log.count(b"[shad-game] " + tag) != 1
                                          for tag in (b"begin", b"init=0 ", b"complete")):
        raise ValueError(f"incomplete guest run (exit {code})")
    discs = DISC.findall(log)
    if len(discs) != 1 or discs[0][1] == b"00000000":
        raise ValueError("missing disc identity")
    serial, crc, _ = discs[0]
    if race and (serial, crc) != (b"SLES-50120", b"a9908033"):
        raise ValueError("unexpected build for the Rumble Racing input sequence")
    if [s["frame"] for s in samples] != list(range(stride, frames, stride)) + [frames]:
        raise ValueError("missing or duplicate captures")
    if any(b["vsync"] <= a["vsync"] for a, b in zip(samples, samples[1:])):
        raise ValueError("VM stopped advancing")
    game = [s for s in samples if s["crc"] == crc.decode()]
    visible = [s for s in game if s["varied"]]
    if not visible:
        raise ValueError("no non-uniform image from the running disc ELF")
    if video and (not visible[-1]["shown"] or (len(game) > 1 and game[-1]["shown"] <= game[0]["shown"])):
        raise ValueError("VideoOut did not advance during the game")
    return dict(serial=serial.decode(), crc=crc.decode(), first_game_sample=game[0]["frame"],
                first_visible_sample=visible[0]["frame"], distinct_images=len({s["rgb_sha256"] for s in visible}))


def validate_pgs(guest_log, renderer_log, code, frames):
    if (code or guest_log.count(b"[shad-game] renderer=pgs-host") != 1 or
            b"[shad-game] renderer=sw" in guest_log or
            renderer_log.count(b"[pgs] complete") != 1 or b"[ERROR]" in renderer_log):
        raise ValueError(f"incomplete paraLLEl-GS run (exit {code})")
    devices = re.findall(rb"\[pgs\] initialized gpu=([^\r\n]+)", renderer_log)
    counters = re.findall(rb"\[pgs\] frames=(\d+) images=(\d+) qwords=(\d+) passes=(\d+) "
                          rb"reused=(\d+) bytes=(\d+)", renderer_log)
    if len(devices) != 1 or not counters:
        raise ValueError("missing Vulkan device or paraLLEl-GS counters")
    count, images, words, passes, reused, size = map(int, counters[-1])
    if count != frames or images + reused > count or not all((images, words, passes, size)):
        raise ValueError("paraLLEl-GS did not render the requested sequence")
    return dict(gpu=devices[0].decode(errors="replace"), frames=count, readbacks=images, gif_qwords=words,
                render_passes=passes, reused=reused, pixel_bytes=size)


@contextmanager
def renderer(args, root, data, folder, report, exe):
    if args.renderer == "sw":
        yield None
        return
    helper = args.pgs_host.resolve(strict=True)
    env = dict(os.environ, HOME=str(root))
    if sys.platform == "darwin":
        env.update(GRANITE_VULKAN_LIBRARY=str(exe.with_name("libvulkan.dylib").resolve(strict=True)),
                   VK_DRIVER_FILES=str(exe.with_name("kosmickrisp_mesa_icd.json").resolve(strict=True)))
    report["pgs_sha256"] = hashlib.sha256(helper.read_bytes()).hexdigest()
    log = folder / "pgs.log"
    # Reserve an ephemeral loopback port before either process starts. The
    # guest and renderer receive the per-run handshake only via private files.
    with socket.socket() as sock, log.open("wb") as stream:
        sock.bind(("127.0.0.1", 0))
        sock.listen(1)
        endpoint = data / "pgs.bin"
        endpoint.write_bytes(struct.pack("!H", sock.getsockname()[1]) + os.urandom(16))
        with endpoint.open("rb") as secret, subprocess.Popen(
                [helper, str(sock.fileno()), str(args.frames)], cwd=root, env=env, pass_fds=(sock.fileno(),),
                stdin=secret, stdout=stream, stderr=subprocess.STDOUT) as proc:
            sock.close()
            try:
                yield proc
                try:
                    code = proc.wait(timeout=10)
                except subprocess.TimeoutExpired as exc:
                    raise ValueError("paraLLEl-GS did not shut down") from exc
                report["pgs"] = validate_pgs((folder / "shad.log").read_bytes(), log.read_bytes(), code, args.frames)
            finally:
                if proc.poll() is None:
                    proc.kill()


def monitor(cmd, root, data, folder, timeout, samples, helper=None):
    log = folder / "shad.log"
    with log.open("wb") as stream, log.open("rb") as reader, subprocess.Popen(
            cmd, cwd=root, env=dict(os.environ, HOME=str(root)), stdout=stream, stderr=subprocess.STDOUT) as proc:
        deadline = time.monotonic() + timeout
        try:
            while True:
                done = proc.poll() is not None
                if helper is not None and helper.poll() not in (None, 0):
                    raise ValueError(f"paraLLEl-GS exited with {helper.returncode}, see pgs.log")
                pos = reader.tell()
                line = reader.readline(1 << 20)
                if len(line) == 1 << 20:
                    raise ValueError("oversized log line")
                if not line and done:
                    return proc.returncode
                if time.monotonic() >= deadline or pos > 64 * 1024 * 1024:
                    raise ValueError("timeout or log limit exceeded")
                if not done and not line.endswith(b"\n"):
                    reader.seek(pos)
                    time.sleep(0.1)
                    continue
                if b"[shad-game]" in line:
                    print(line[line.index(b"[shad-game]"):].split(b"\x1b")[0].decode(errors="replace").strip(), flush=True)
                    sample = collect(line, data, folder)
                    if sample:
                        samples.append(sample)
        finally:
            if proc.poll() is None:
                proc.kill()


def run(args, folder, report):
    guest = args.guest.resolve(strict=True)
    exe = args.shad.resolve(strict=True)
    bios = args.bios.resolve(strict=True)
    disc = args.disc.resolve(strict=True)
    suffix = disc.suffix.lower()
    script = plan(args.frames, args.every, not args.no_video, suffix, args.press, args.rumble, args.renderer == "pgs")
    if not disc.is_file() or not bios.is_file() or bios.stat().st_size not in (4 << 20, 8 << 20):
        raise ValueError("expected a local disc file and a PS2 BIOS dump")
    marker = b"/data/caliza/pgs.bin" if args.renderer == "pgs" else b"[shad-game] begin"
    if marker not in guest.read_bytes():
        raise ValueError("expected a shad-game eboot")
    with tempfile.TemporaryDirectory(prefix="caliza-game-") as tmp:
        root = Path(tmp).resolve()
        check_space(root, 80 << 20)
        check_space(folder)
        data = root / "data/caliza"
        app = root / "app"
        for sub in ("savedata", "trophy", "inputs"):
            (root / "user/home/1000" / sub).mkdir(parents=True)
        for sub in ("bios", "cache", "cheats", "gamesettings", "input", "logs", "memcards",
                    "patches", "snaps", "sstates", "textures"):
            (data / sub).mkdir(parents=True)
        shutil.copytree(RESOURCES, app / "resources")
        shutil.copyfile(guest, app / "eboot.bin")
        snapshot(bios, data / "bios/bios.bin")
        snapshot(disc, data / ("disc" + suffix))
        (data / "run.txt").write_text(script)
        (folder / "run.txt").write_text(script)
        report.update(guest_sha256=hashlib.sha256((app / "eboot.bin").read_bytes()).hexdigest(),
                      shad_sha256=hashlib.sha256(exe.read_bytes()).hexdigest(), samples=[])
        cmd = [exe, "-g", app / "eboot.bin", "-f", "false", "--mount", root / "data", "/data"]
        start = time.monotonic()
        try:
            with renderer(args, root, data, folder, report, exe) as helper:
                code = monitor(cmd, root, data, folder, args.timeout, report["samples"], helper)
                if code:
                    raise ValueError(f"shadPS4 exited with {code}, see shad.log")
        finally:
            report["elapsed_seconds"] = round(time.monotonic() - start, 3)
            if (data / "boot-trace.log").is_file():
                shutil.copyfile(data / "boot-trace.log", folder / "boot-trace.log")
        report.update(validate((folder / "shad.log").read_bytes(), code, report["samples"], args.frames,
                               args.every, not args.no_video, args.rumble))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bios", type=Path, required=True)
    parser.add_argument("--disc", type=Path, required=True)
    parser.add_argument("--shad", type=Path, default=BUILD / "caliza-shad-test/v0.21.0/shadps4")
    parser.add_argument("--guest", type=Path, default=HOME / "game/eboot.bin")
    parser.add_argument("--renderer", choices=("sw", "pgs"), default="sw",
                        help="CPU renderer or host-assisted paraLLEl-GS")
    parser.add_argument("--pgs-host", type=Path, default=HOME / "pgs-host")
    parser.add_argument("--out", type=Path, default=HOME / "runs")
    parser.add_argument("--frames", type=int)
    parser.add_argument("--every", type=int, default=30)
    parser.add_argument("--timeout", type=int, default=600)
    parser.add_argument("--press", action="append", default=[], metavar="FIRST:LAST:BUTTON",
                        help="inclusive presentation interval, repeatable. Buttons = " + ", ".join(BUTTONS))
    parser.add_argument("--rumble", "--race", action="store_true", help="attempt a single race on SLES-50120")
    parser.add_argument("--no-video", action="store_true", help="skip VideoOut flips, keep PNG captures")
    args = parser.parse_args(argv)
    if args.frames is None:
        args.frames = (3000 if args.renderer == "pgs" else 2680) if args.rumble else 600
    if not 1 <= args.timeout <= 7200:
        parser.error("timeout must be 1..7200 seconds")
    os.umask(0o077)
    args.out.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(dir=args.out.resolve(), prefix="game-"))
    print(folder, flush=True)
    report = dict(boot_verified=False, renderer=args.renderer)
    try:
        run(args, folder, report)
        report["boot_verified"] = True
        print(f"Boot verified for {report['serial']} ({report['crc']})")
    except (OSError, ValueError) as exc:
        report["error"] = str(exc)
        print(exc, file=sys.stderr)
        return 1
    finally:
        (folder / "summary.json").write_text(json.dumps(report, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
