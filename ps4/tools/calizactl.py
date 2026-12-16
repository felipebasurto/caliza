#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Launch a named PS2 disc on shadPS4 or control a paired Caliza Lab console."""
import argparse
import ftplib
import http.client
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import caliza_lab as lab
import shad_game

CONFIG = Path.home() / ".config/calizactl"


def write_config(path, value):
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    f = tempfile.NamedTemporaryFile(mode="w", dir=path.parent, delete=False)
    tmp = Path(f.name)
    try:
        with f:
            json.dump(value, f)
        tmp.replace(path)
    finally:
        tmp.unlink(missing_ok=True)


def profile(name):
    if not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}", name):
        raise argparse.ArgumentTypeError("use a short game name, e.g. rumble")
    return CONFIG / "games" / (name + ".json")


def console_host():
    if os.getenv("PS4_HOST"):
        return lab.address(os.environ["PS4_HOST"])
    config = CONFIG / "console.json"
    if not config.exists():
        raise lab.LabError("run calizactl connect IP or set PS4_HOST first")
    return lab.address(json.loads(config.read_text())["host"])


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, prog="calizactl")
    commands = parser.add_subparsers(dest="action", required=True)
    add = commands.add_parser("add", help="register local paths without copying a game")
    add.add_argument("game", type=profile)
    add.add_argument("--bios", type=Path, required=True)
    add.add_argument("--disc", type=Path, required=True)
    add.add_argument("--renderer", choices=("sw", "pgs"), default="pgs")
    commands.add_parser("list", help="list local game names")
    tracker = commands.add_parser("tracker", help="export local Lab and Gym runs as review-ready CSV")
    tracker.add_argument("--root", type=Path, default=lab.HOME / "caliza-lab-runs")
    tracker.add_argument("--window", nargs=2, type=int, metavar=("FIRST", "LAST"),
                         help="measure presented FPS for inclusive boot.log ticks, starting at t+2 or later")
    launch = commands.add_parser("launch", help="boot a local game, e.g. launch rumble --race")
    launch.add_argument("game", type=profile)
    launch.add_argument("options", nargs=argparse.REMAINDER, help="shad_game options, including --frames and --press")
    connect = commands.add_parser("connect", help="verify and remember a Caliza Lab PS4")
    connect.add_argument("host", type=lab.address)
    connect.add_argument("--pair", action="store_true", help="first use only, pair via console FTP before connecting")
    ps4 = commands.add_parser("ps4", help="forward commands to Caliza Lab, e.g. ps4 launch SLES-50120 --load-slot 2")
    ps4.add_argument("command", help="list, launch, status, logs, frame, pad, save, load, return or another Lab command")
    ps4.add_argument("options", nargs=argparse.REMAINDER)
    args = parser.parse_args(argv)
    if args.action == "tracker":
        import caliza_tracker
        return caliza_tracker.export(args.root, sys.stdout, args.window)
    if args.action == "connect":
        keyfile = Path.home() / ".config/caliza-lab" / (args.host + ".key")
        if args.pair:
            lab.pair(args.host, keyfile)
        elif not keyfile.is_file():
            raise lab.LabError("no local Lab key for this IP, use connect IP --pair with FTP enabled")
        result = lab.main([args.host, "status"])
        if result == 0:
            write_config(CONFIG / "console.json", dict(host=args.host))
        return result
    if args.action == "ps4":
        options = args.options
        if args.command == "launch" and options and not options[0].startswith("-"):
            options = ["--game", *options]
        return lab.main([console_host(), args.command, *options])
    if args.action == "list":
        games = []
        for path in sorted((CONFIG / "games").glob("*.json")):
            item = json.loads(path.read_text())
            games.append(dict(game=path.stem, renderer=item["renderer"],
                              available=all(Path(item[k]).is_file() for k in ("bios", "disc"))))
        print(json.dumps(games, indent=2))
        return 0
    if args.action == "add":
        bios, disc = args.bios.resolve(strict=True), args.disc.resolve(strict=True)
        if not bios.is_file() or bios.stat().st_size not in (4 << 20, 8 << 20):
            parser.error("expected a 4 or 8 MiB PS2 BIOS file")
        if not disc.is_file() or disc.suffix.lower() not in shad_game.FORMATS:
            parser.error("expected a local CHD, ISO or single-track BIN")
        write_config(args.game, dict(bios=str(bios), disc=str(disc), renderer=args.renderer))
        print(json.dumps(dict(game=args.game.stem, renderer=args.renderer)))
        return 0
    if not args.game.is_file():
        parser.error("unknown game, use calizactl list or register it with calizactl add")
    item = json.loads(args.game.read_text())
    return shad_game.main(["--bios", item["bios"], "--disc", item["disc"],
                           "--renderer", item["renderer"], *args.options])


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (lab.LabError, *ftplib.all_errors, http.client.HTTPException, argparse.ArgumentTypeError,
            ValueError, KeyError, TypeError, subprocess.SubprocessError) as exc:
        sys.exit(f"calizactl: {exc}")
