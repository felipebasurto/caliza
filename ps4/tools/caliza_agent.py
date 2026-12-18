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
import secrets
import time
from urllib.parse import urlsplit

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
    return "\n".join(["### Caliza · PS4 automated checks",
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


PINNED_BUILD = None


def endpoint(value):
    url = urlsplit(value if "://" in value else "http://" + value)
    port = url.port if url.port is not None else 8844
    if (url.scheme != "http" or url.username is not None or not url.hostname or
            url.path not in ("", "/") or url.query or not 8844 <= port <= 8851):
        raise argparse.ArgumentTypeError("use the HTTP address shown in Diagnostics")
    return lab.address(url.hostname), port


def connect(console):
    host, port = console.host, console.args.port
    probe = lab.request(host, port, "/api/probe", {})
    if probe.get("build") != console.args.build or not probe.get("session"):
        raise ValueError("use Caliza.pkg and caliza.pyz from the same download")
    key = lab.local_key(console.keyfile).decode("ascii")
    if probe.get("vm_running") or probe.get("mode") != "menu":
        try:
            console.status(console.args.build)
        except lab.Refused:
            raise ValueError("return to the library to connect this computer") from None
        return
    code = f"{secrets.randbelow(1000000):06d}"
    headers = {"X-Caliza-Key": key, "X-Caliza-Session": probe["session"]}
    deadline = time.monotonic() + 85
    printed = False
    while time.monotonic() < deadline:
        try:
            reply = lab.request(host, port, "/api/control/pair", headers, code.encode())
        except lab.Refused as error:
            if error.status == 409:
                raise ValueError("another request is pending, wait 90 seconds") from None
            raise ValueError("check Computer access in Diagnostics and disconnect any previous computer") from None
        if reply.get("paired") is True:
            return
        if reply.get("paired") is not False:
            raise ValueError("unexpected pairing response")
        if not printed:
            print(f"On PS4, open Diagnostics > Connect computer. Only allow if the code is {code}.",
                  file=sys.stderr, flush=True)
            printed = True
        time.sleep(1)
    raise ValueError("connection timed out, run the command again")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    for action in ("test", "list", "status", "launch", "logs", *lab.CONTROL):
        sub = commands.add_parser(action)
        sub.add_argument("address", type=endpoint, help="PS4 address from Diagnostics")
        if action == "test":
            group = sub.add_mutually_exclusive_group(required=True)
            group.add_argument("--all", action="store_true")
            group.add_argument("--game", action="append")
            sub.add_argument("--duration", type=int, default=60)
            sub.add_argument("--script", type=Path)
        if action == "launch":
            sub.add_argument("--game", required=True)
        if action in lab.CONTROL:
            sub.add_argument("--run-id", required=True)
        if action == "pad":
            sub.add_argument("--buttons", nargs="+", choices=lab.BUTTONS)
            sub.add_argument("--sticks", nargs=4, type=int)
            sub.add_argument("--ms", type=int)
        if action in ("save", "load"):
            sub.add_argument("--slot", required=True, type=int)
        if action == "logs":
            sub.add_argument("--once", action="store_true")
            sub.add_argument("--fps", action="store_true")
        if action in ("test", "frame"):
            sub.add_argument("--out", type=Path, default=Path.home() / "Caliza-tests")
    view = commands.add_parser("report")
    view.add_argument("batch", type=Path)
    view.add_argument("--serial")
    view.add_argument("--issue", type=int)
    view.add_argument("--approve")
    args = parser.parse_args(argv)
    if args.action != "report":
        if not PINNED_BUILD or not BUILD.fullmatch(PINNED_BUILD):
            raise ValueError("run caliza.pyz from the matching Caliza download")
        host, port = args.address
        forwarded = [host, "run" if args.action == "test" else args.action,
                     "--build", PINNED_BUILD, "--port", str(port)]
        for name, value in vars(args).items():
            if name in ("action", "address") or value is None or value is False:
                continue
            flag = "--" + name.replace("_", "-")
            if name == "game" and isinstance(value, list):
                for game in value:
                    forwarded.extend([flag, game])
            else:
                forwarded.append(flag)
                if value is not True:
                    forwarded.extend(map(str, value if isinstance(value, list) else [value]))
        return lab.main(forwarded, connect=connect)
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


def cli():
    try:
        sys.exit(main())
    except (lab.LabError, *ftplib.all_errors, http.client.HTTPException, ValueError, KeyError,
            TypeError, subprocess.SubprocessError) as error:
        sys.exit(f"Caliza: {error}")



if __name__ == "__main__":
    cli()
