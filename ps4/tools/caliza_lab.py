#!/usr/bin/env python3
"""Deploy Caliza Lab through Lodestar and run repeatable PS4 tests on a trusted LAN."""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import codecs
import ftplib
import hashlib
import http.client
import io
import ipaddress
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib

LOGS = {"boot": "boot.log", "emu": "emulog.txt", "stderr": "stderr.log"}
CONTROL = ("pad", "frame", "save", "load", "return")
TITLE = "ZERU00001"
CONTENT = "IV0000-ZERU00001_00-CALIZA0000000000"
HOME = Path.home() / "ps4-build-work"
DEFAULT_PKG = HOME / "caliza-lab-out" / (CONTENT + ".pkg")
BUTTONS = dict(zip("l3 r3 start up right down left l2 r2 l1 r1 triangle circle cross square".split(),
                   (1 << n for n in range(1, 16))))
BUTTONS["select"] = 1 << 30


class LabError(Exception):
    pass


def warming_up_for_restore(status):
    # Both renderers can acknowledge an early restore yet draw only sky.
    if status["elf_crc"] == "73E68475":
        return status["frames"] < 520
    # Rumble Racing can update the HUD without drawing the track on early loads.
    if status["elf_crc"] == "A9908033":
        return status["frames"] < 1000
    # Underground 2 needs a valid scanout before switching to the race.
    return status["elf_crc"] == "0197EBD0" and status["frames"] < 180


class PresentationStats:
    """Parse complete boot.log lines, including records split across HTTP reads."""
    def __init__(self):
        self.tail = b""
        self.baseline = False

    def feed(self, chunk):
        *lines, tail = (self.tail + chunk).split(b"\n")
        self.tail = tail[-4096:]
        for line in lines:
            if not line.startswith(b"[threads] "):
                continue
            # The first WSI delta includes all library presents since startup.
            if not self.baseline:
                self.baseline = True
                continue
            present = re.search(rb" pres=(\d+)/(\d+)(?:\s|$)", line)
            fields = dict(re.findall(rb" (\w+)=(-?\d+)", line))
            window = int(fields.get(b"gpu_window_ms", 0))
            if not present or window <= 0:
                continue
            row = dict(present_fps=round(int(present[1]) * 1000 / window, 2),
                       present_errors=int(present[2]), window_ms=window)
            for name in ("ee_busy_ms", "gpu_busy_ms", "ee_waitgs_ms", "ee_waitvu_ms", "ee_throttle_ms"):
                value = int(fields.get(name.encode(), -1))
                row[name] = value if value >= 0 else None
            yield row


class Refused(LabError):
    def __init__(self, path, status, message):
        super().__init__(f"{path} HTTP {status} {message}")
        self.status = status


def address(value):
    ip = ipaddress.IPv4Address(value)
    if not any(ip in ipaddress.ip_network(net) for net in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")):
        raise argparse.ArgumentTypeError("use the PS4's private LAN IPv4 address")
    return str(ip)


def request(host, port, path, headers, body=None, raw=False, timeout=6):
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        conn.request("GET" if body is None else "POST", path, body=body, headers=headers)
        res = conn.getresponse()
        data = res.read(12 * 1024 * 1024 + 1)
        if len(data) > 12 * 1024 * 1024:
            raise LabError("response too large")
        if res.status not in (200, 202):
            raise Refused(path, res.status, data[:256].decode(errors="replace"))
        if raw:
            return data
        value = json.loads(data)
        if not isinstance(value, dict):
            raise LabError(f"invalid response from {path}")
        return value
    finally:
        conn.close()


def package(path):
    meta = json.loads(Path(str(path) + ".lab.json").read_text())
    size = path.stat().st_size
    if not 1024**2 <= size < 1024**3:
        raise LabError("unexpected package size")
    data = path.read_bytes()
    if (data[:4] != b"\x7fCNT" or data[64:101] != CONTENT.encode() + b"\0"
            or int.from_bytes(data[0x430:0x438], "big") != len(data)
            or not re.fullmatch(r"caliza-[0-9a-f]{12,40}", meta["build"])
            or not re.fullmatch(r"[0-9]{2}\.[0-9]{2}", meta["version"])
            or hashlib.sha256(data).hexdigest() != meta["sha256"]):
        raise LabError("Caliza Lab package identity, length or SHA-256 mismatch")
    return meta, data


def ftp(host):
    client = ftplib.FTP(timeout=12)
    client.connect(host, int(os.getenv("PS4_FTP_PORT", "2121")))
    client.login()
    return client


def installed(host, expected_size=None):
    digest = hashlib.sha256()
    with ftp(host) as client:
        path = f"/user/app/{TITLE}/app.pkg"
        # During an installer prompt the old package may remain for minutes.
        # SIZE can rule it out cheaply, but only a full digest confirms success.
        if expected_size is not None:
            try:
                client.voidcmd("TYPE I")
                size = client.size(path)
            except ftplib.error_perm:
                size = None  # Some FTP servers permit RETR but lack SIZE.
            if size is not None and size != expected_size:
                return None
        try:
            client.retrbinary(f"RETR {path}", digest.update, blocksize=131072)
        except ftplib.error_perm as error:
            if str(error).startswith("550"):
                return None
            raise
    return digest.hexdigest()


def local_key(keyfile):
    keyfile.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
    if not keyfile.exists():
        with keyfile.open("x") as f:
            if hasattr(os, "fchmod"):
                os.fchmod(f.fileno(), 0o600)
            f.write(secrets.token_hex(32))
    key = keyfile.read_bytes()
    if not re.fullmatch(b"[a-f0-9]{64}", key):
        raise LabError("invalid local key")
    return key


def pair(host, keyfile):
    key = local_key(keyfile)
    with ftp(host) as client:
        for directory in ("/data/caliza", "/data/caliza/lab"):
            try:
                client.cwd(directory)
            except ftplib.error_perm:
                client.mkd(directory)
                client.cwd(directory)
        remote = io.BytesIO()
        try:
            client.retrbinary("RETR key", remote.write)
        except ftplib.error_perm as error:
            if not str(error).startswith("550"):
                raise
            tmp = "key-" + secrets.token_hex(8)
            client.storbinary("STOR " + tmp, io.BytesIO(key))
            client.rename(tmp, "key")
            client.retrbinary("RETR key", remote.write)
        if not secrets.compare_digest(remote.getvalue(), key):
            raise LabError("PS4 already paired with another key. No replacement attempted.")


def validate_card(data):
    if len(data) not in (8 * 2048 * 528, 16 * 2048 * 528) or not data.startswith(b"Sony PS2 Memory Card Format "):
        raise LabError("expected a formatted 8 or 16 MiB PS2 card with ECC")


def read_card(client, name):
    buf = io.BytesIO()

    def receive(chunk):
        if buf.tell() + len(chunk) > 16 * 2048 * 528:
            raise LabError("unexpected card size")
        buf.write(chunk)

    client.retrbinary("RETR " + name, receive, blocksize=131072)
    data = buf.getvalue()
    validate_card(data)
    return data


def seed_card(host, run, path):
    with path.open("rb") as f:
        data = f.read(16 * 2048 * 528 + 1)
    validate_card(data)
    with ftp(host) as client:
        client.cwd("/data/caliza/lab")
        try:
            client.cwd("cards")
        except ftplib.error_perm:
            client.mkd("cards")
            client.cwd("cards")
        # Never replace Mcd001.ps2. Each launch gets a new random name.
        name = run + ".ps2"
        if name in {Path(p).name for p in client.nlst()}:
            raise LabError("test card already exists")
        client.storbinary("STOR " + name, io.BytesIO(data), blocksize=131072)
        if read_card(client, name) != data:
            raise LabError("test card readback mismatch")
    return hashlib.sha256(data).hexdigest()


def png(ppm):
    match = re.match(rb"P6\n(\d{1,3}) (\d{1,3})\n255\n", ppm)
    if not match:
        raise LabError("bad frame header")
    w, h = map(int, match.groups())
    rgb = ppm[match.end():]
    if not (0 < w <= 640 and 0 < h <= 480 and len(rgb) == w * h * 3):
        raise LabError("bad frame dimensions")

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    rows = b"".join(b"\0" + rgb[i:i + w*3] for i in range(0, len(rgb), w*3))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")), max(rgb) < 12


def grid(ppm):
    """16 by 12 RGB averages of a frame already validated by png()."""
    _, dimensions, _, rgb = ppm.split(b"\n", 3)
    w, h = map(int, dimensions.split())
    cells = []
    for y in range(12):
        top = y*h//12
        bottom = max(top+1, (y+1)*h//12)
        for x in range(16):
            left = x*w//16
            right = max(left+1, (x+1)*w//16)
            pixels = b"".join(rgb[3*(row*w+left):3*(row*w+right)] for row in range(top, bottom))
            cells.extend(sum(pixels[c::3]) // (len(pixels)//3) for c in range(3))
    return bytes(cells).hex()


def script(steps):
    result = []
    for step in steps:
        if set(step) - {"at", "buttons", "sticks", "ms"}:
            raise LabError("unknown script field")
        at, ms = step["at"], step.get("ms", 120)
        sticks = step.get("sticks", [128] * 4)
        if (type(at) not in (int, float) or not 0 <= at <= 3600 or type(ms) != int or not 16 <= ms <= 10000
                or len(sticks) != 4 or any(type(x) != int or not 0 <= x <= 255 for x in sticks)):
            raise LabError("invalid script timing or sticks")
        mask = 0
        for button in step.get("buttons", []):
            mask |= BUTTONS[button]
        result.append((at, " ".join(map(str, [mask, *sticks, ms]))))
    return sorted(result)


class Console:
    def __init__(self, args):
        self.args = args
        self.host = args.host
        self.keyfile = args.key or Path.home() / ".config/caliza-lab" / (self.host + ".key")
        self.session = self.run = ""
        self.supervision = ""

    def api(self, action, body=None, raw=False):
        headers = {"X-Caliza-Key": self.keyfile.read_text().strip(),
                   "X-Caliza-Session": self.session, "X-Caliza-Run": self.run}
        if self.supervision and action in ("launch", "launch-card"):
            headers["X-Caliza-Supervise"] = self.supervision
        if getattr(self.args, "profile_ee", False) and action in ("launch", "launch-card"):
            headers["X-Caliza-Profile-EE"] = "1"
        route = "/api/control/" if getattr(self.args, "build", None) else "/api/lab/"
        return request(self.host, self.args.port, route + action, headers,
                       None if body is None else body.encode(), raw)

    def send(self, action, body):
        if self.api(action, body).get("accepted") is not True:
            raise LabError(f"{action} was not accepted")

    def status(self, build=None):
        s = self.api("status")
        if (not s["session"] or s["mode"] not in ("menu", "game") or type(s["vm_running"]) != bool
                or type(s["owned"]) != bool or type(s["frames"]) != int or type(s["shelf_frames"]) != int):
            raise LabError("invalid probe")
        if build and build != s["build"]:
            raise LabError("wrong running build: " + s["build"])
        if (getattr(self.args, "profile_ee", False) and self.run and s["owned"] and s["run"] == self.run
                and s.get("profile_ee_requested") is not True):
            raise LabError("Caliza did not acknowledge the EE profile request")
        return s

    def wait_menu(self, build, previous="", timeout=90):
        deadline = time.monotonic() + timeout
        last = None
        while time.monotonic() < deadline:
            try:
                s = self.status(build)
                if (s["mode"] == "menu" and not s["vm_running"] and s["session"] != previous
                        and not s["run"] and last and s["session"] == last["session"]
                        and s["shelf_frames"] > last["shelf_frames"]):
                    self.session, self.run = s["session"], ""
                    return s
                last = s
            except (OSError, http.client.HTTPException):
                last = None
            time.sleep(.5)
        raise LabError("no fresh, rendering library on the expected build")

    def wake(self, *action):
        exe = HOME / "caliza-lab-tools/node_modules/.bin/ps4-waker"
        binary = str(exe) if exe.exists() else shutil.which("ps4-waker")
        if not binary or not (Path.home() / ".ps4-wake.credentials.json").is_file():
            raise LabError("ps4-waker is not paired. Open Caliza Lab once and use run, or pair console control.")
        if action == ("start", TITLE) or action == ("standby",):
            command = ["node", str(Path(__file__).with_name("lab_start.cjs")), binary, self.host, action[0]]
        else:
            command = [binary, "--failfast", "-d", self.host, *action]
        subprocess.run(command, check=True, timeout=35)

    def deploy(self, meta, data):
        headers = {"X-Lodestar": "1", "Content-Type": "application/octet-stream"}
        if os.getenv("LODESTAR_PIN"):
            headers["X-Lodestar-PIN"] = os.environ["LODESTAR_PIN"]
        info = request(self.host, self.args.lodestar, f"/api/check?size={len(data)}", headers, data[:1048576])
        # Lodestar can mark small homebrew as unsuitable for mounting or already installed.
        # Check the decoded SFO before requesting the separate install path.
        if info.get("title") not in ("Caliza", "Caliza Lab") or (
                info.get("title_id"), info.get("content_id"), info.get("pkg_size"),
                info.get("app_ver"), info.get("kind")) != (TITLE, CONTENT, len(data), meta["version"], "game"):
            raise LabError("Lodestar could not validate the Caliza Lab package")
        pair(self.host, self.keyfile)
        current = installed(self.host, len(data))
        if current == meta["sha256"]:
            print("Already installed, SHA-256 verified")
            return
        try:
            old = self.status()
        except ConnectionRefusedError:
            old = None
        if old:
            if old["mode"] != "menu" or old["vm_running"] or old["run"]:
                raise LabError("Caliza is busy. Will not interrupt a game.")
            self.session = old["session"]
            self.send("exit", "exit-menu")
            for _ in range(30):
                time.sleep(.5)
                try:
                    self.status()
                except ConnectionRefusedError:
                    break
            else:
                raise LabError("Caliza did not close")
        filename = "Caliza-" + meta["sha256"][:12] + ".pkg"
        response = request(self.host, self.args.lodestar, "/api/upload?install=1&name=" + filename,
                           headers, data, timeout=120)
        if response.get("ok") is not True:
            raise LabError("Lodestar rejected the upload")
        print("Upload accepted. Waiting for installed package verification.", flush=True)
        deadline = time.monotonic() + self.args.install_timeout
        while time.monotonic() < deadline:
            time.sleep(5)
            if installed(self.host, len(data)) == meta["sha256"]:
                print("Installed, SHA-256 verified")
                return
        # This log can span multiple attempts. Only report a refusal for this
        # exact package and never infer successful installation from log text.
        try:
            log = request(self.host, self.args.lodestar, "/api/log", headers, timeout=3).get("log")
        except (OSError, http.client.HTTPException, LabError, ValueError):
            log = None
        if isinstance(log, str):
            for line in reversed(log.splitlines()):
                if "[install]" not in line or "/" + filename + ":" not in line:
                    continue
                if "0x80990088" in line.lower():
                    raise LabError("install unconfirmed. Lodestar logged 0x80990088 for this package "
                                   "(application already installed). Use the console package installer "
                                   "to reinstall Caliza Lab. No uninstall attempted.")
                if "copy kept" not in line:
                    break
        raise LabError("install unconfirmed. Check PS4 notifications before retrying. No uninstall attempted.")

    def catalog(self, build):
        self.wait_menu(build)
        for _ in range(90):
            result = self.api("games")
            if not result["scanning"] and result["games"]:
                if result["scan_error"]:
                    print("Partial scan:", result["scan_error"], file=sys.stderr)
                return result["games"]
            time.sleep(1)
        raise LabError("no launchable catalog or scan still running")

    def capture(self, path):
        self.send("frame", "")
        for _ in range(30):
            time.sleep(.1)
            try:
                ppm = self.api("frame", raw=True)
                image, dark = png(ppm)
            except Refused as error:
                if error.status == 409:
                    continue
                raise
            path.write_bytes(image)
            info = {"file": path.name, "dark": dark, "sha256": hashlib.sha256(image).hexdigest()}
            if self.supervision:
                info["grid"] = grid(ppm)
            return info
        raise LabError("frame timeout")

    def checkpoint(self, action, slot):
        job = self.api(action, str(slot))
        if job.get("accepted") is not True or not job.get("id"):
            raise LabError(f"{action} not queued")
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            time.sleep(.15)
            state = self.api("checkpoint")
            if state["id"] != job["id"]:
                raise LabError("checkpoint request changed")
            if state["pending"] is False:
                if state["error"]:
                    raise LabError(state["error"])
                return {"action": action, "slot": slot, "id": job["id"]}
        raise LabError("checkpoint completion unconfirmed")

    def log_chunk(self, source, offset):
        data = self.api(f"logs?source={source}&offset={offset}", raw=True)
        header, sep, payload = data.partition(b"\n")
        if not sep or not re.fullmatch(rb"[0-9]+ [0-9]+", header):
            raise LabError("invalid log header")
        start, size = map(int, header.split())
        if start != (offset if offset <= size else 0) or len(payload) != min(32768, size - start):
            raise LabError("invalid log range")
        return start, size, payload

    def follow(self, stop, folder=None, live=True, once=False, fps=False):
        offsets = dict.fromkeys(("boot",) if fps else LOGS, 0)
        stats = PresentationStats() if fps else None
        decoders = {key: codecs.getincrementaldecoder("utf-8")("replace") for key in offsets}
        limits = {}
        # Poll in round-robin order so a verbose renderer cannot starve the other files.
        while True:
            final = stop.is_set()
            backlog = False
            for source, offset in offsets.items():
                if once and source in limits and offset >= limits[source]:
                    continue
                for attempt in range(3):
                    try:
                        start, size, chunk = self.log_chunk(source, offset)
                        break
                    except (OSError, http.client.HTTPException):
                        if attempt == 2 or stop.wait(.2):
                            raise
                if once:
                    size = limits[source] = min(size, limits.get(source, size))
                    chunk = chunk[:max(0, size - start)]
                if start < offset:
                    decoders[source].reset()
                    if fps:
                        stats = PresentationStats()
                    elif live:
                        print(f"[{source}] log restarted", flush=True)
                if chunk:
                    if folder:
                        with (folder / LOGS[source]).open("ab") as out:
                            out.write(chunk)
                    if fps:
                        for sample in stats.feed(chunk):
                            print(json.dumps(sample), flush=True)
                    elif live:
                        text = decoders[source].decode(chunk)
                        # Avoid forwarding terminal escape sequences from game metadata.
                        text = re.sub(r"[\x00-\x08\x0b-\x1f\x7f-\x9f]", "?", text)
                        if text:
                            print(f"[{source}] {text}", end="" if text.endswith("\n") else "\n", flush=True)
                offsets[source] = start + len(chunk)
                backlog |= offsets[source] < size
            if final:
                if backlog:
                    raise LabError("logs incomplete at end of run")
                return
            if not backlog:
                if once:
                    return
                stop.wait(.35)

    def record_logs(self, stop, folder, result):
        try:
            self.follow(stop, folder, self.args.live)
        except (LabError, OSError, ValueError, http.client.HTTPException) as error:
            result["log_error"] = str(error)

    def send_launch(self, game, result):
        if self.args.card:
            result["card_sha256"] = seed_card(self.host, self.run, self.args.card)
            result["card_run"] = self.run
            self.send("launch-card", game["id"])
        else:
            self.send("launch", game["id"])

    def launch(self, game, build):
        self.run = secrets.token_hex(32)
        result = {}
        self.send_launch(game, result)
        deadline = time.monotonic() + self.args.boot_timeout
        while time.monotonic() < deadline:
            s = self.status(build)
            if s["session"] != self.session or s["run"] != self.run:
                raise LabError(s["failure"] or "session or launch changed")
            if s["owned"] and s["mode"] == "game" and s["vm_running"] and s["elf_crc"] != "00000000":
                if self.args.crc and self.args.crc != s["elf_crc"]:
                    raise LabError("unexpected game executable")
                if self.args.load_slot:
                    if warming_up_for_restore(s):
                        time.sleep(.25)
                        continue
                    result["loaded"] = self.checkpoint("load", self.args.load_slot)
                    s = self.status(build)
                    if (s["session"] != self.session or s["run"] != self.run or not s["owned"]
                            or s["mode"] != "game" or not s["vm_running"] or s["elf_crc"] == "00000000"):
                        raise LabError("game changed during checkpoint restore")
                    if self.args.crc and self.args.crc != s["elf_crc"]:
                        raise LabError("unexpected game executable after restore")
                return dict(s, **result)
            time.sleep(.25)
        raise LabError("game boot timeout")

    def control(self, build):
        args = self.args
        s = self.status(build)
        if not s["owned"] or s["run"] != args.run_id:
            raise LabError("this game does not belong to the requested run")
        self.session, self.run = s["session"], s["run"]
        if args.action == "return":
            self.send("return", "return-to-library")
            return self.wait_menu(build, self.session)
        if not s["vm_running"] or s["mode"] != "game" or s["elf_crc"] == "00000000":
            raise LabError("game is not running")
        if args.action == "pad":
            body = script([dict(at=0, buttons=args.buttons, sticks=args.sticks, ms=args.ms)])[0][1]
            self.send("pad", body)
            return {"sent": body}
        if args.action == "frame":
            args.out.mkdir(parents=True, mode=0o700, exist_ok=True)
            path = args.out / f"frame-{time.time_ns()}.png"
            return dict(self.capture(path), path=str(path.resolve()))
        return self.checkpoint(args.action, args.slot)

    def observe(self, build, steps, result, folder):
        start = time.monotonic()
        baseline = previous = None
        next_step = 0
        next_frame = 0
        initial_scanout_error = None
        deadline = start + self.args.boot_timeout + self.args.duration
        while time.monotonic() < deadline:
            s = self.status(build)
            now = time.monotonic()
            result["samples"].append(dict(s, seconds=round(now - start, 3)))
            if s["session"] != self.session or s["run"] != self.run:
                raise LabError(s["failure"] or "session or launch changed")
            if s["mode"] != "game" or not s["owned"] or not s["vm_running"] or s["elf_crc"] == "00000000":
                if previous:
                    raise LabError("game stopped or executable lost")
                if now - start >= self.args.boot_timeout:
                    raise LabError("game boot timeout")
                time.sleep(.5)
                continue
            if self.supervision and s.get("supervision") != getattr(self, "expected_profile", self.supervision):
                raise LabError("requested supervision profile is not active")
            if not re.fullmatch("[0-9A-F]{8}", s["elf_crc"]) or (self.args.crc and self.args.crc != s["elf_crc"]):
                raise LabError("unexpected game executable")
            if self.args.load_slot and "loaded" not in result:
                if warming_up_for_restore(s):
                    if now - start >= self.args.boot_timeout:
                        raise LabError("game boot timeout before checkpoint restore")
                    time.sleep(.25)
                    continue
                result["loaded"] = self.checkpoint("load", self.args.load_slot)
                # Re-sample the live VM before starting the timer or sending any input.
                deadline += time.monotonic() - now
                continue
            if previous:
                if (previous["elf_crc"], previous["game_sequence"]) != (s["elf_crc"], s["game_sequence"]):
                    raise LabError("game or ELF changed during test")
                if s["frames"] < previous["frames"]:
                    raise LabError("frame counter regressed")
                if s["frames"] == previous["frames"]:
                    if now - progress > 5:
                        raise LabError("frame counter stalled")
                    baseline = None
                else:
                    progress = now
            else:
                first = progress = now
                result["boot_seconds"] = round(now - start, 3)
            if baseline is None:
                baseline = (now, s["frames"])
            previous = s
            elapsed = now - first
            while next_step < len(steps) and steps[next_step][0] <= elapsed:
                self.send("pad", steps[next_step][1])
                result["inputs"].append([round(elapsed, 3), steps[next_step][1]])
                next_step += 1
            if self.args.capture and elapsed >= next_frame:
                try:
                    frame = self.capture(folder / f"frame-{len(result['images']):03d}.png")
                    result["images"].append(dict(frame, seconds=round(elapsed, 3)))
                except LabError as error:
                    result["image_error"] = str(error)
                    # Vulkan can have no scanout during the first post-load probe.
                    # Keep the diagnostic and retry on the next owned sample only.
                    warming = (isinstance(error, Refused) and error.status == 503
                               and "renderer returned no image" in str(error)
                               and result.get("loaded") and next_frame == 0)
                    if warming:
                        initial_scanout_error = str(error)
                    elif not isinstance(error, Refused) or error.status != 409:
                        next_frame = float("inf")
                else:
                    if initial_scanout_error and result.get("image_error") == initial_scanout_error:
                        result["initial_scanout_error"] = result.pop("image_error")
                        initial_scanout_error = None
                    # Do not synthesize confirmations on unknown menus. A single
                    # Start can reveal whether a static title screen is interactive.
                    if (getattr(self.args, "probe_start", False) and elapsed >= 10 and not steps
                            and not self.args.load_slot and not result["inputs"] and not frame["dark"]
                            and len(result["images"]) >= 3 and elapsed + .2 < self.args.duration
                            and len({f["sha256"] for f in result["images"][-3:]}) == 1):
                        press = script([dict(at=0, buttons=["start"])])[0][1]
                        self.send("pad", press)
                        result["inputs"].append([round(time.monotonic() - first, 3), press])
                next_frame += self.args.capture
            if now - baseline[0] >= self.args.duration:
                result["counter_hz"] = round((s["frames"] - baseline[1]) / (now - baseline[0]), 2)
                if next_step != len(steps):
                    raise LabError("script not completed")
                if self.args.save_slot:
                    result["saved"] = self.checkpoint("save", self.args.save_slot)
                if result["images"] and all(f["dark"] for f in result["images"]):
                    return "dark_samples"
                if len(result["images"]) > 1 and len({f["sha256"] for f in result["images"]}) == 1:
                    return "identical_samples"
                return "boot_progress"
            # Deliver timed presses between probes without mistaking two rapid
            # commands in one video frame for a stalled VM.
            until = now + .5
            while next_step < len(steps) and first + steps[next_step][0] < until:
                time.sleep(max(0, first + steps[next_step][0] - time.monotonic()))
                self.send("pad", steps[next_step][1])
                result["inputs"].append([round(time.monotonic() - first, 3), steps[next_step][1]])
                next_step += 1
            time.sleep(max(0, until - time.monotonic()))
        raise LabError("continuous progress window not reached")

    def test(self, game, build, steps, folder):
        self.wait_menu(build)
        self.run = secrets.token_hex(32)
        result = {"build": build, "game": game, "verdict": "inconclusive", "samples": [], "inputs": [], "images": []}
        folder.mkdir(mode=0o700)
        if self.supervision:
            result.update(session=self.session, run=self.run, profile=getattr(self, "expected_profile", self.supervision))
            save(folder / "result.json", result)
        stop = threading.Event()
        logger = threading.Thread(target=self.record_logs, args=(stop, folder, result), daemon=True)
        try:
            self.send_launch(game, result)
            logger.start()
            result["verdict"] = self.observe(build, steps, result, folder)
        except (LabError, *ftplib.all_errors, http.client.HTTPException, ValueError, KeyError) as error:
            result["error"] = str(error)
        finally:
            stop.set()
            if logger.ident is not None:
                logger.join()
            save(folder / "result.json", result)
            try:
                current = self.status(build)
                if current["session"] == self.session and current["run"] == self.run and current["owned"]:
                    try:
                        report = request(self.host, self.args.port, "/api/report", {}, raw=True, timeout=12)
                        (folder / "report.txt").write_bytes(report)
                    except (LabError, OSError, http.client.HTTPException) as error:
                        result["report_error"] = str(error)
                    self.send("return", "return-to-library")
                    self.wait_menu(build, self.session)
                elif current["mode"] == "menu" and not current["run"]:
                    self.wait_menu(build)
                else:
                    raise LabError("cannot confirm ownership, stopping batch")
                result["library_ready"] = True
            except (OSError, LabError, http.client.HTTPException, KeyError, ValueError) as error:
                result["library_ready"] = False
                result["recovery_error"] = str(error)
            save(folder / "result.json", result)
        return result


def save(path, result):
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(result, indent=2) + "\n")
    tmp.replace(path)


def main(argv=None, connect=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", type=address)
    parser.add_argument("action", choices=["deploy", "start", "status", "list", "run", "cycle", "wake", "standby",
                                           "logs", "launch", "pull-card", *CONTROL])
    parser.add_argument("--pkg", type=Path, default=DEFAULT_PKG)
    parser.add_argument("--build", help="pin runtime commands to the full caliza-<commit> reported by status")
    parser.add_argument("--key", type=Path)
    parser.add_argument("--port", type=int, default=8844)
    parser.add_argument("--lodestar", type=int, default=8780)
    parser.add_argument("--install-timeout", type=int, default=180)
    parser.add_argument("--boot-timeout", type=int, default=90)
    parser.add_argument("--duration", type=int, default=60)
    parser.add_argument("--capture", type=int, default=0, help="sample the GS every N seconds (0 disables readbacks)")
    parser.add_argument("--card", type=Path, help="use a fresh copy of this PS2 card in slot 1 for a single launch")
    parser.add_argument("--live", action="store_true", help="also print logs during a batch")
    parser.add_argument("--profile-ee", action="store_true", help="request an EE profile for one launch")
    parser.add_argument("--once", action="store_true", help="read available logs and exit")
    parser.add_argument("--fps", action="store_true", help="logs only, print PS4 presentation and thread metrics as JSON lines")
    parser.add_argument("--run-id", help="run returned by launch, required for interactive game control")
    parser.add_argument("--buttons", nargs="+", choices=BUTTONS, default=[])
    parser.add_argument("--sticks", nargs=4, type=int, default=[128] * 4)
    parser.add_argument("--ms", type=int, default=120)
    parser.add_argument("--slot", type=int, choices=range(2, 10))
    parser.add_argument("--save-slot", type=int, choices=range(2, 10), help="save a new checkpoint at the end of one test")
    parser.add_argument("--load-slot", type=int, choices=range(2, 10), help="restore after launch or before starting one test")
    parser.add_argument("--script", type=Path)
    parser.add_argument("--crc", type=str.upper)
    parser.add_argument("--out", type=Path, default=HOME / "caliza-lab-runs")
    titles = parser.add_mutually_exclusive_group()
    titles.add_argument("--game", action="append", help="exact serial or catalog ID (repeatable)")
    titles.add_argument("--all", action="store_true")
    args = parser.parse_args(argv)
    if args.build and (args.action not in ("list", "run", "status", "logs", "launch", *CONTROL) or not re.fullmatch(r"caliza-[0-9a-f]{40}", args.build)):
        parser.error("--build needs a runtime command and a full caliza-<commit>")
    if args.fps and args.action != "logs":
        parser.error("--fps requires logs")
    if args.profile_ee and (len(args.game or []) != 1 or args.action not in ("launch", "run", "cycle")):
        parser.error("--profile-ee requires launch/run/cycle with one game")
    if not (1 <= args.duration <= 3600 and 1 <= args.boot_timeout <= 600 and 1 <= args.install_timeout <= 900
            and 0 <= args.capture <= 3600 and 8844 <= args.port <= 8851):
        parser.error("invalid timeout, duration, capture interval or port")
    if args.action in ("run", "cycle") and not (args.game or args.all):
        parser.error("select --game SERIAL or --all")
    if args.card and (args.action not in ("run", "cycle", "launch") or len(args.game or []) != 1):
        parser.error("--card requires one game with run, cycle or launch")
    if (args.action in CONTROL or args.run_id is not None) and not re.fullmatch("[a-f0-9]{64}", args.run_id or ""):
        parser.error("use --run-id from launch or status")
    if args.action in ("save", "load") and not args.slot:
        parser.error("specify --slot 2..9")
    if args.action == "launch" and len(args.game or []) != 1:
        parser.error("launch requires one --game")
    if args.save_slot and args.action not in ("run", "cycle"):
        parser.error("--save-slot requires run or cycle")
    if (args.save_slot or args.load_slot) and (len(args.game or []) != 1 or args.action not in ("run", "cycle", "launch")
                                               or args.save_slot == args.load_slot):
        parser.error("checkpoint options require launch/run/cycle, one game and distinct slots")
    if args.crc and (not args.game or len(args.game) != 1 or not re.fullmatch("[0-9A-F]{8}", args.crc)
                     or args.crc == "00000000"):
        parser.error("--crc requires one game and a nonzero 8-digit hexadecimal CRC")
    if args.script and (not args.game or len(args.game) != 1):
        parser.error("use a separate input script for each game")
    steps = script(json.loads(args.script.read_text())) if args.script else []
    if any(at + int(body.split()[-1]) / 1000 > args.duration for at, body in steps):
        parser.error("input exceeds the test duration")
    console = Console(args)
    if connect:
        connect(console)
    if args.action == "wake":
        console.wake()
        return 0
    if args.action == "status":
        print(json.dumps(console.status(args.build), indent=2))
        return 0
    if args.action == "logs":
        s = console.status(args.build)
        console.session, console.run = s["session"], s["run"]
        try:
            console.follow(threading.Event(), once=args.once, fps=args.fps)
        except KeyboardInterrupt:
            pass
        return 0
    # A release bundle pins the running source revision without needing
    # a second local copy of the installer. Deployment still hashes the PKG.
    if args.build:
        meta, data = {"build": args.build}, None
    else:
        meta, data = package(args.pkg)
    build = meta["build"]
    if args.action == "pull-card":
        console.wait_menu(build, timeout=5)
        with ftp(args.host) as client:
            client.cwd("/data/caliza/lab/cards")
            data = read_card(client, (args.run_id or "Mcd001") + ".ps2")
        console.wait_menu(build, timeout=5)
        args.out.mkdir(parents=True, mode=0o700, exist_ok=True)
        path = Path(tempfile.mkdtemp(prefix="card-", dir=args.out)) / "slot1.ps2"
        path.write_bytes(data)
        print(json.dumps({"path": str(path.resolve()), "sha256": hashlib.sha256(data).hexdigest()}))
        return 0
    if args.action in CONTROL:
        print(json.dumps(console.control(build), indent=2))
        return 0
    if args.action == "standby":
        console.wait_menu(build, timeout=5)
        console.wake("standby")
        return 0
    if args.action in ("deploy", "cycle"):
        console.deploy(meta, data)
        if args.action == "deploy":
            return 0
    if args.action in ("start", "cycle"):
        console.wake("start", TITLE)
        console.wait_menu(build)
        print("Running", build)
        if args.action == "start":
            return 0
    games = console.catalog(build)
    if args.action == "list":
        print(json.dumps(games, ensure_ascii=False, indent=2))
        return 0
    if args.game:
        selected = []
        for wanted in args.game:
            matches = [g for g in games if wanted in (g["serial"], g["id"])]
            if not wanted or len(matches) != 1:
                raise LabError(f"unknown or ambiguous game {wanted!r}, use list and the exact id")
            selected.append(matches[0])
        games = selected
    if args.action == "launch":
        print(json.dumps(console.launch(games[0], build), indent=2))
        return 0
    args.out.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="batch-", dir=args.out))
    print("Private evidence:", root, flush=True)
    summary = []
    for i, game in enumerate(games):
        result = console.test(game, build, steps, root / f"{i:04d}")
        summary.append({k: v for k, v in result.items() if k != "samples"})
        save(root / "summary.json", summary)
        print(f"Test {i+1}/{len(games)}" if args.build else game["title"], result["verdict"],
              *(result[k] for k in ("error", "recovery_error", "image_error", "log_error") if k in result), flush=True)
        if not result["library_ready"]:
            break
    if args.build:
        from caliza_agent import report
        review = root / "review.md"
        review.write_text(report(root) + "\n", encoding="utf-8")
        print("Local summary:", review, flush=True)
    return int(any(r["verdict"] != "boot_progress" or not r["library_ready"] or "image_error" in r or "log_error" in r
                   for r in summary))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (LabError, *ftplib.all_errors, http.client.HTTPException, ValueError, KeyError,
            TypeError, subprocess.SubprocessError) as exc:
        sys.exit(f"Caliza Lab: {exc}")
