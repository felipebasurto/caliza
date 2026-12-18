#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run paired PS4 checks and share only reviewed numeric results."""
import argparse
import ftplib
import hashlib
import http.client
import json
import math
from pathlib import Path
import re
import subprocess
import sys

import caliza_lab as lab

REPO = "felipebasurto/caliza"
SERIAL = re.compile(r"[A-Z]{4}-[0-9]{5}")
BUILD = re.compile(r"caliza-[0-9a-f]{40}")
VERDICTS = {"boot_progress": "Counter advanced", "dark_samples": "Dark frames",
            "identical_samples": "Identical frames", "inconclusive": "Inconclusive"}


def scene_summary(path):
    # Reconstruct only bounded numbers. A raw log can include paths, IPs and secrets.
    groups = [[], []]
    previous = pending = None
    if not path.is_file() or path.is_symlink():
        return ["—", "—"]
    with path.open("rb") as stream:
        for line in stream:
            if line.startswith(b"[scene]"):
                m = re.fullmatch(rb"\[scene\] ms=([0-9]{1,5}) vsync=([0-9]{1,4}) csc=([0-9]{1,9}) ee=([0-9]{1,4}) gpu=(-1|[0-9]{1,4})", line.rstrip())
                pending = list(map(int, m.groups())) if m else None
            if line.startswith(b"[boot] game: "):
                previous = pending = None
            tick = re.match(rb"\[boot\] t\+([0-9]{1,8})s state=([0-9]+) ", line)
            if tick:
                now = int(tick[1]) if tick[2] == b"2" else None
                if pending and previous is not None and now == previous + 1:
                    ms, vsync, csc, ee, gpu = pending
                    if 500 <= ms <= 2500 and ee <= 1000 and gpu <= 1000:
                        groups[int(csc > 0)].append(pending)
                previous, pending = now, None

    def describe(samples):
        if not samples:
            return "—"
        seconds = sum(s[0] for s in samples) / 1000
        gpu = [s[4] for s in samples if s[4] >= 0]
        gpu_text = f"{sum(gpu)/len(gpu)/10:.0f}%" if gpu else "?"
        return (f"{sum(s[1] for s in samples)/seconds:.1f} over {seconds:.1f}s"
                f" · {sum(s[3] for s in samples)/len(samples)/10:.0f}%/{gpu_text}")
    return [describe(g) for g in groups]


def report(root, serial=None):
    rows = []
    for path in sorted(root.glob("[0-9]*/result.json")):
        if path.is_symlink() or path.parent.is_symlink():
            continue
        result = json.loads(path.read_bytes())
        disc = result["game"]["serial"]
        if serial and serial != disc:
            continue
        if not SERIAL.fullmatch(disc):
            disc = "Unknown"
        build = result["build"]
        if not BUILD.fullmatch(build):
            raise ValueError("unrecognized build")
        rate = result.get("counter_hz")
        hz = f"{rate:.2f}" if type(rate) in (float, int) and math.isfinite(rate) and 0 <= rate <= 1000 else "—"
        state = VERDICTS[result["verdict"]]
        if result.get("library_ready") is not True or any(k in result for k in ("error", "image_error", "log_error")):
            state += " (check run)"
        sample = next((s for s in reversed(result["samples"]) if s.get("owned") and
                       s.get("vm_running") and s.get("build") == build), {})
        renderer = "PGS" if sample.get("pgs") is True else "Other" if sample.get("pgs") is False else "?"
        log = path.parent / "boot.log"
        plain, csc = scene_summary(log)
        if renderer == "PGS" and log.is_file() and not log.is_symlink():
            with log.open("rb") as stream:
                for line in stream:
                    m = re.match(rb"^\[pgs\] super sampling X(1|2|4|8|16)(?: ordered)? \(", line)
                    if m:
                        renderer = f"PGS X{int(m[1])}"
        rows.append(f"| {disc} | {build[7:19]} | {renderer} | {state} | {hz} | {plain} | {csc} |")
    if not rows:
        raise ValueError("no matching completed tests")
    return "\n".join(["### Caliza Lab · PS4 automated checks",
        "Boot progress alone cannot confirm gameplay, graphics or sound. Rates are emulated VSync/s, including menus.",
        "Log windows show rate, duration and EE/GPU load. CSC means IPU color conversion activity, which can occur outside movies.",
        "", "| Disc | Build | Renderer | Observation | Run | Without CSC | With CSC |",
        "|---|---|---|---|---|---|---|", *rows])


def share(body, issue, approval):
    # Approval is bound to the exact public text and destination.
    if issue < 1 or len(body) > 60000:
        raise ValueError("check the issue number or narrow the report with --serial")
    url = f"https://github.com/{REPO}/issues/{issue}"
    digest = hashlib.sha256((url + "\n" + body).encode()).hexdigest()
    if not approval:
        print(body)
        print(f"\nPublic destination: {url}\nAfter review, repeat with --approve {digest}", file=sys.stderr)
        return
    if approval != digest:
        raise ValueError("report or destination changed, preview again")
    endpoint = f"repos/{REPO}/issues/{issue}"
    cmd = ["gh", "api", "--hostname", "github.com"]
    info = json.loads(subprocess.check_output([*cmd, endpoint]))
    if "pull_request" in info or info.get("html_url") != url or info.get("state") != "open":
        raise ValueError("select an open Caliza issue")
    subprocess.run([*cmd, endpoint + "/comments", "--method", "POST", "--input", "-", "--jq", ".html_url"],
                   input=json.dumps({"body": body}).encode(), check=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("pair").add_argument("host", type=lab.address)
    sub = commands.add_parser("test")
    sub.add_argument("host", type=lab.address)
    group = sub.add_mutually_exclusive_group(required=True)
    group.add_argument("--all", action="store_true")
    group.add_argument("--game", action="append")
    sub.add_argument("--duration", type=int, default=60)
    sub.add_argument("--out", type=Path, default=Path.home() / "Caliza-tests")
    view = commands.add_parser("report")
    view.add_argument("batch", type=Path)
    view.add_argument("--serial")
    view.add_argument("--issue", type=int)
    view.add_argument("--approve")
    args = parser.parse_args(argv)
    if args.action == "pair":
        lab.pair(args.host, Path.home() / ".config/caliza-lab" / (args.host + ".key"))
        print("Paired. Turn off FTP and start Caliza.")
        return 0
    if args.action == "test":
        stamp = Path(__file__).with_name("BUILD.txt")
        if not stamp.is_file():
            raise ValueError("use the agent ZIP from the matching Caliza release")
        build = stamp.read_text().strip()
        if not BUILD.fullmatch(build):
            raise ValueError("invalid agent build stamp")
        games = ["--all"] if args.all else [s for game in args.game for s in ("--game", game)]
        return lab.main([args.host, "run", "--build", build, "--duration", str(args.duration),
                         "--out", str(args.out), *games])
    if args.issue is not None and not args.serial:
        parser.error("select the game for this public issue with --serial")
    if args.approve and args.issue is None:
        parser.error("--approve requires --issue")
    if args.serial and not SERIAL.fullmatch(args.serial):
        parser.error("use a disc ID such as SLES-51897")
    body = report(args.batch, args.serial)
    if args.issue is None:
        print(body)
    else:
        share(body, args.issue, args.approve)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (lab.LabError, *ftplib.all_errors, http.client.HTTPException, ValueError, KeyError,
            TypeError, subprocess.SubprocessError) as error:
        sys.exit(f"Caliza: {error}")
