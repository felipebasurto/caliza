# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepare private review rows from Lab and Gym evidence, without contacting the console."""
import csv
import json
import math
import re
import sys

FIELDS = ("Game Region Serial CRC Build Console Status Visuals Audio Performance "
          "Settings Recommendation Notes Source Evidence").split()


def settings(log, sample):
    values = []
    if sample.get("pgs") is True:
        values.append("paraLLEl-GS")
    if log.is_file() and not log.is_symlink():
        with log.open("rb") as stream:
            for line in stream:
                renderer = re.match(rb"\[boot\] renderer: (hardware|software) ", line)
                if renderer and sample.get("pgs") is False:
                    values.append(renderer[1].decode())
                perf = re.match(rb"\[boot\] runtime perf: EECycleRate=(-?\d+) EECycleSkip=(\d+) vuThread=([01]) ", line)
                if perf:
                    values.extend(["MTVU " + ("on" if perf[3] == b"1" else "off"),
                                   f"EE rate {int(perf[1])} / skip {int(perf[2])}"])
                    break
    if sample.get("profile_ee_requested"):
        values.append("EE profiling requested")
    return " · ".join(values)


def scene_fps(log, window):
    """Pair WSI deltas with the following running VM tick, excluding startup."""
    first, last = window
    expected = first
    count = duration = errors = 0
    pending = None
    if first < 2 or last < first or log.is_symlink():
        raise ValueError("invalid scene window")
    with log.open("rb") as stream:
        for line in stream:
            if line.startswith(b"[threads] "):
                pending = re.search(rb" gpu_window_ms=(\d+) .*?pres=(\d+)/(\d+)(?:\s|$)", line)
            tick = re.match(rb"\[boot\] t\+(\d+)s state=(\d+)\b", line)
            if not tick:
                continue
            if first <= int(tick[1]) <= last:
                if int(tick[1]) != expected or tick[2] != b"2" or not pending or not int(pending[1]):
                    raise ValueError("incomplete or paused scene")
                duration += int(pending[1])
                count += int(pending[2])
                errors += int(pending[3])
                expected += 1
            pending = None
    if expected != last + 1:
        raise ValueError("scene outside log")
    return f"{count * 1000 / duration:.2f} presented FPS", (
        f"Log t+{first}–{last}s, {duration/1000:.3f} s, {errors} presentation errors")


def draft(result, folder, window=None):
    game = result["game"]
    title = " ".join(game["title"].split())
    if title.startswith(("=", "+", "-", "@")):
        title = "'" + title
    serial = game["serial"]
    build = re.fullmatch(r"caliza-([0-9a-f]{7,40})", result["build"])
    sample = next((s for s in reversed(result["samples"]) if s.get("owned") and s.get("vm_running")
                   and s.get("build") == result["build"] and s.get("elf_crc") != "00000000"), {})
    crc = sample.get("elf_crc", "")
    hz = result.get("counter_hz")
    rate = f"{hz:.2f} VSync/s" if isinstance(hz, (int, float)) and math.isfinite(hz) and hz >= 0 else ""
    images = result["images"]
    visual = {"dark_samples": "Dark captures", "identical_samples": "Identical captures"}
    notes = ["Checkpoint restored" if result.get("loaded") else "No confirmed restore",
             f"Screenshots {len(images)}", f"Inputs sent {len(result['inputs'])}"]
    if window:
        rate, timing = scene_fps(folder / "boot.log", window)
        notes.append(timing)
    if result["verdict"] != "boot_progress" or not result.get("library_ready") or any(
            key in result for key in ("error", "recovery_error", "image_error", "log_error")):
        notes.append("Check run errors")
    return [title, "", serial if re.fullmatch(r"[A-Z]{4}-[0-9]{5}", serial) else "",
            crc if re.fullmatch(r"[0-9A-F]{8}", crc) else "", build[1][:12] if build else "",
            "PS4", "Needs review", visual.get(result["verdict"], "Unchecked"), "Unchecked", rate,
            settings(folder / "boot.log", sample), "Not compared", " · ".join(notes), "Lab", ""]


def export(root, stream, window=None):
    if not root.is_dir():
        raise ValueError("Lab evidence directory not found")
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(FIELDS)
    failures = 0
    for path in sorted(root.rglob("result.json")):
        if path.is_symlink():
            continue
        try:
            result = json.loads(path.read_bytes())
            if "library_ready" not in result:  # Gym also saves a record before launch.
                continue
            row = draft(result, path.parent, window)
        except (OSError, ValueError, KeyError, TypeError, AttributeError):
            failures += 1
            print(f"Skipped unreadable Lab result: {path.relative_to(root)}", file=sys.stderr)
            continue
        writer.writerow(row)
    return int(bool(failures))
