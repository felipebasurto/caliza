#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Supervise PS4 Lab runs, keep private evidence, retry bounded failures and compare builds."""
import argparse
import contextlib
import fcntl
import ftplib
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import shutil
import signal
import secrets
import statistics
import subprocess
import sys
import tempfile
import time

import caliza_lab as lab
import lab_candidate

ERRORS = (lab.LabError, *ftplib.all_errors, http.client.HTTPException, subprocess.SubprocessError,
          ValueError, TypeError, KeyError)
CREDS = Path.home() / ".ps4-wake.credentials.json"
WAKER = lab.HOME / "caliza-lab-tools/node_modules/.bin/ps4-waker"
SERIOUS = re.compile(rb"SIGSEGV|SIGBUS|segmentation fault|VK_ERROR_DEVICE_LOST|\[pgs-black\] ALERT", re.I)


def local_check(pkg):
    meta, _ = lab.package(pkg)
    return dict(package=meta, waker=bool(shutil.which("node") and (WAKER.exists() or shutil.which("ps4-waker"))),
                pairing_file=CREDS.is_file(), free_gib=round(shutil.disk_usage(pkg).free / 1024**3, 1))


def cases(catalog, plan):
    if not catalog or (plan is not None and (not isinstance(plan, list) or not plan)):
        raise lab.LabError("empty catalog or plan")
    if plan is None:
        plan = [{"game": g["id"]} for g in catalog]
    jobs = []
    for row in plan:
        if not isinstance(row, dict) or set(row) - {"game", "slot", "crc", "steps", "card"}:
            raise lab.LabError("unknown plan field")
        matches = [g for g in catalog if row["game"] and row["game"] in (g["serial"], g["id"])]
        if len(matches) != 1:
            raise lab.LabError("missing or ambiguous game in plan")
        slot, crc = row.get("slot"), row.get("crc")
        if slot is not None and (type(slot) != int or not 2 <= slot <= 9):
            raise lab.LabError("expected slot 2..9")
        if crc is not None and (not re.fullmatch("[A-F0-9]{8}", crc) or crc == "00000000"):
            raise lab.LabError("invalid ELF CRC")
        job = dict(game=matches[0], crc=crc, slot=slot, steps=row.get("steps", []))
        lab.script(job["steps"])
        if row.get("card"):
            path = Path(row["card"]).expanduser().resolve()
            with path.open("rb") as f:
                data = f.read(16 * 2048 * 528 + 1)
            lab.validate_card(data)
            job.update(card=str(path), card_sha256=hashlib.sha256(data).hexdigest())
        jobs.append(job)
    return jobs


def uniform(frame):
    rgb = bytes.fromhex(frame["grid"])
    return rgb == rgb[:3] * 192


def assess(folder, result):
    images = result["images"]
    issues = []
    for flag in ("image_error", "log_error", "error", "recovery_error"):
        if flag in result:
            issues.append(flag)
    if result["verdict"] != "boot_progress":
        issues.append(result["verdict"])
    if len(images) < 3:
        issues.append("too_few_images")
    else:
        last = images[-3:]
        if all(i["dark"] for i in last):
            issues.append("black_tail")
        elif len({i["sha256"] for i in last}) == 1:
            issues.append("static_tail")
        elif all(uniform(i) for i in last):
            issues.append("solid_tail")
    logs = 0
    faults = set()
    for name in lab.LOGS.values():
        path = folder / name
        if path.exists():
            logs += path.stat().st_size
            with path.open("rb") as f:
                for line in f:
                    faults.update(m.decode("ascii", "replace") for m in SERIOUS.findall(line))
    if not logs:
        issues.append("no_logs")
    if faults:
        issues.append("renderer_or_crash_log")
    samples = [s for s in result["samples"] if s.get("owned") and s.get("elf_crc") != "00000000"]
    return dict(issues=issues, faults=sorted(faults), bytes_logged=logs, images=len(images),
                pgs=bool(samples and samples[-1].get("pgs")), crc=samples[-1]["elf_crc"] if samples else None,
                rate=result.get("counter_hz"), profile=result["profile"], folder=folder.name,
                recovered=result.get("recovered", False), build=result["build"])


def compare(root, before, after):
    """Visual differences flag candidates for review. Motion and timing also change pixels."""
    if not before["crc"] or before["crc"] != after["crc"] or before["pgs"] != after["pgs"]:
        return {"comparable": False}
    a, b = [json.loads((root / r["folder"] / "result.json").read_text()) for r in (before, after)]
    if (a["game"]["id"] != b["game"]["id"] or a.get("card_sha256") != b.get("card_sha256") or
            a.get("loaded", {}).get("slot") != b.get("loaded", {}).get("slot") or
            len(a["inputs"]) != len(b["inputs"]) or
            any(x[1] != y[1] or abs(x[0] - y[0]) > 1 for x, y in zip(a["inputs"], b["inputs"]))):
        return {"comparable": False}
    diffs = []
    for x, y in zip(a["images"], b["images"]):
        if abs(x["seconds"] - y["seconds"]) > 1:
            continue
        left, right = bytes.fromhex(x["grid"]), bytes.fromhex(y["grid"])
        if len(left) == len(right) == 576:
            diffs.append(round(sum(abs(i-j) for i, j in zip(left, right)) / 576, 2))
    if len(diffs) < 3:
        return {"comparable": False}
    tail_aligned = all(abs(x["seconds"] - y["seconds"]) <= 1
                       for x, y in zip(a["images"][-3:], b["images"][-3:]))
    return dict(comparable=True, tail_aligned=tail_aligned, pairs=len(diffs), median_rgb_delta=statistics.median(diffs),
                max_rgb_delta=max(diffs), review=max(diffs) >= 20 or bool(after["issues"]),
                counter_hz_delta=round(after["rate"] - before["rate"], 2) if after["rate"] and before["rate"] else None)


class Gym:
    def __init__(self, console, root, meta):
        self.console, self.args, self.root, self.meta = console, console.args, root, meta
        self.state = {"options": {}, "host": console.host, "baseline": meta, "records": [], "status": "starting",
                      "duration": self.args.duration, "capture": self.args.capture, "relaunches": 0}
        self.start = time.monotonic()

    def write(self, status):
        self.state["status"] = status
        lab.save(self.root / "summary.json", self.state)
        print(status, flush=True)

    def ready(self, previous="", timeout=90):
        s = self.console.wait_menu(self.meta["build"], previous, timeout)
        if s.get("lab_protocol") != 2:
            raise lab.LabError("this PKG lacks supervised launches")
        return s

    def recover(self, result, folder):
        # A failed connection is not proof of a crash. Check for an orderly
        # restart or the exact VM we own before attempting a single relaunch.
        c = self.console
        for delay in (1, 3, 6):
            time.sleep(delay)
            try:
                s = c.status(self.meta["build"])
            except (OSError, http.client.HTTPException):
                continue
            if s["mode"] == "menu" and not s["run"]:
                self.ready(timeout=12)
                return "library"
            if (not s["owned"] or s["session"] != result["session"] or s["run"] != result["run"]
                    or s.get("supervision") != result["profile"]):
                raise lab.LabError("another session is active, recovery stopped")
            c.session, c.run = result["session"], result["run"]
            try:
                c.send("return", "return-to-library")
            except lab.Refused as error:
                if error.status != 409:
                    raise
            self.ready(result["session"], 100)
            return "watchdog"
        if self.args.manual or self.state["relaunches"] >= 3:
            raise lab.LabError("Caliza unavailable and automatic relaunch disabled or exhausted")
        # Confirm the installed build before asking the paired console to start
        # it. lab_start.cjs refuses other apps and never accepts system prompts.
        if lab.installed(c.host) != self.meta["sha256"]:
            raise lab.LabError("cannot verify installed package during recovery")
        self.state["relaunches"] += 1
        self.write("relaunching")
        c.wake("start", lab.TITLE)
        self.ready(result["session"])
        try:
            raw = lab.request(c.host, self.args.port, "/api/report", {}, raw=True, timeout=12)
            (folder / "after-relaunch.txt").write_bytes(raw)
        except ERRORS as error:
            result["relaunch_report_error"] = str(error)
        return "relaunch"

    def run_one(self, index, job, profile, label):
        if (time.monotonic() - self.start >= self.args.minutes * 60 or
                shutil.disk_usage(self.root).free < 512 * 1024**2):
            raise lab.LabError("session time or disk budget reached")
        c = self.console
        c.expected_profile = profile
        # A rebuilt candidate must select the rule on its own.
        c.supervision = "gym" if label == "candidate" else profile
        self.args.crc, self.args.load_slot = job["crc"], job["slot"]
        self.args.card = Path(job["card"]) if job.get("card") else None
        if self.args.card and (self.args.card.stat().st_size > 16 * 2048 * 528 or
                               hashlib.sha256(self.args.card.read_bytes()).hexdigest() != job["card_sha256"]):
            raise lab.LabError("seed card changed")
        folder = self.root / f"{index:04}-{label}-{secrets.token_hex(5)}"
        self.state["active"] = folder.name
        self.write(f"testing {folder.name}")
        result = c.test(job["game"], self.meta["build"], lab.script(job["steps"]), folder)
        if not result["library_ready"]:
            result["recovered"] = self.recover(result, folder)
            lab.save(folder / "result.json", result)
        if result.get("card_sha256") != job.get("card_sha256"):
            result["error"] = "card identity mismatch"
        result["profile"] = profile
        lab.save(folder / "result.json", result)
        record = assess(folder, result)
        record.update(index=index, label=label)
        self.state["records"].append(record)
        self.state.pop("active", None)
        self.write("recorded " + folder.name + " " + ", ".join(record["issues"]))
        return record

    def baseline(self, index, job):
        first = self.run_one(index, job, "gym", "base")
        if not first["issues"]:
            return
        if first["profile"] != "gym" or not first["pgs"] or not set(first["issues"]) & {
                "black_tail", "solid_tail", "static_tail", "renderer_or_crash_log", "image_error"}:
            self.run_one(index, job, "gym", "retry")
            return
        trial = self.run_one(index, job, "compat", "compat")
        trial["comparison"] = compare(self.root, first, trial)
        # A static title screen is not grounds to change the game settings.
        if not self.args.auto_fix or not eligible(job, first, trial):
            return
        repeat = self.run_one(index, job, "gym", "confirm-base")
        confirm = self.run_one(index, job, "compat", "confirm-compat")
        confirm["comparison"] = compare(self.root, repeat, confirm)
        if eligible(job, repeat, confirm):
            self.state.setdefault("fixes", []).append(job["game"]["serial"])

    def candidate(self, jobs):
        serials = sorted(set(self.state.get("fixes", [])))
        if not self.args.candidate and not serials:
            return
        if self.args.manual:
            raise lab.LabError("candidate deployment needs paired title control")
        version = int(self.meta["version"].replace(".", "")) + 1
        if version > 9999:
            raise lab.LabError("package version exhausted")
        version = f"{version//100:02d}.{version%100:02d}"
        commit = self.args.candidate or self.meta["build"][7:]
        if "candidate" not in self.state:
            if time.monotonic() - self.start >= self.args.minutes * 60:
                raise lab.LabError("time budget reached before build")
            self.write("building candidate")
            folder = self.root / "candidate"
            if folder.exists() or folder.is_symlink():
                folder = self.root / ("candidate-" + secrets.token_hex(5))
            pkg = lab_candidate.build(commit, version, folder, serials)
            self.state["candidate_folder"] = folder.name
            self.state["candidate"] = lab.package(pkg)[0]
            self.write("candidate ready")
        name = self.state["candidate_folder"]
        if not re.fullmatch("candidate(-[0-9a-f]{10})?", name):
            raise lab.LabError("invalid candidate folder")
        pkg = self.root / name / lab.DEFAULT_PKG.name
        meta, data = lab.package(pkg)
        if meta != self.state["candidate"]:
            raise lab.LabError("candidate artifact changed")
        if time.monotonic() - self.start >= self.args.minutes * 60:
            raise lab.LabError("time budget reached before installation")
        self.write("installing candidate")
        self.console.deploy(meta, data)
        self.meta = meta
        self.console.wake("start", lab.TITLE)
        self.ready()
        current = self.console.catalog(meta["build"])
        for i, job in enumerate(jobs):
            if job["game"] not in current:
                raise lab.LabError("catalog changed after deployment")
            records = [r for r in self.state["records"] if r["index"] == i]
            if any(r["label"] == "candidate" and "comparison" in r for r in records):
                continue
            self.console.supervision = "compat" if job["game"]["serial"] in serials else "gym"
            test = self.run_one(i, job, self.console.supervision, "candidate")
            test["comparison"] = compare(self.root, records[0], test)
            self.write("compared " + test["folder"])

    def run(self, plan):
        if self.args.resume:
            old = json.loads((self.root / "summary.json").read_text())
            for key in ("host", "baseline", "duration", "capture", "options"):
                if old[key] != self.state[key]:
                    raise lab.LabError("resume configuration mismatch")
            self.state = old
            if old["status"] == "complete":
                return self.finish()
            active = old.get("active")
            if active and not re.fullmatch(r"[0-9]{4,}-[a-z-]+-[0-9a-f]{10}", active):
                raise lab.LabError("invalid active test folder")
            if active and (self.root / active / "result.json").is_file():
                folder = self.root / active
                result = json.loads((folder / "result.json").read_text())
                if not result.get("library_ready"):
                    self.meta = old.get("candidate", old["baseline"])
                    result["recovered"] = self.recover(result, folder)
                    self.meta = old["baseline"]
                    lab.save(folder / "result.json", result)
                old.pop("active", None)
            if "candidate" in old:
                self.candidate(old["jobs"])
                return self.finish()
        elif self.args.deploy:
            meta, data = lab.package(self.args.pkg)
            if meta != self.meta:
                raise lab.LabError("baseline changed")
            self.console.deploy(meta, data)
            self.console.wake("start", lab.TITLE)
        self.ready()
        catalog = self.console.catalog(self.meta["build"])
        jobs = cases(catalog, plan) if not self.args.resume else self.state["jobs"]
        for job in jobs:
            if job["game"] not in catalog:
                raise lab.LabError("catalog changed since interrupted run")
            if any(at + int(body.split()[-1])/1000 > self.args.duration for at, body in lab.script(job["steps"])):
                raise lab.LabError("route exceeds test duration")
        if self.args.auto_fix:
            serials = [g["serial"] for g in catalog]
            if any(not (job["slot"] and job["crc"] and job.get("card") and
                        serials.count(job["game"]["serial"]) == 1 and
                        lab_candidate.SERIAL.fullmatch(job["game"]["serial"])) for job in jobs):
                raise lab.LabError("auto-fix needs unique serials, pinned slots, CRCs and private card seeds")
        self.state["jobs"] = jobs
        self.state.setdefault("finished", [])
        self.write("ready")
        for i, job in enumerate(jobs):
            if i in self.state["finished"]:
                continue
            self.baseline(i, job)
            self.state["finished"].append(i)
            self.write(f"finished {i+1}/{len(jobs)}")
        self.candidate(jobs)
        return self.finish()

    def finish(self):
        if self.args.standby and self.state["status"] != "complete":
            self.ready(timeout=8)
            self.console.wake("standby")
        self.write("complete")
        return int(any(r["issues"] or r.get("comparison", {}).get("review") or
                       not r.get("comparison", {}).get("comparable", True) for r in self.state["records"]))


def eligible(job, failed, trial):
    return (job["slot"] is not None and job["crc"] and job.get("card_sha256") and
            lab_candidate.SERIAL.fullmatch(job["game"]["serial"]) and failed["pgs"] and trial["pgs"] and
            failed["crc"] == trial["crc"] == job["crc"] and "black_tail" in failed["issues"] and
            not (set(failed["issues"]) - {"black_tail", "dark_samples"}) and not trial["issues"] and
            trial["comparison"]["comparable"] and trial["comparison"]["tail_aligned"])


@contextlib.contextmanager
def awake(host, directory):
    # Prevent idle system sleep only while this process is supervising.
    with (directory / (host + ".lock")).open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        helper = None
        if sys.platform == "darwin":
            helper = subprocess.Popen(["/usr/bin/caffeinate", "-i", "-w", str(os.getpid())])
        try:
            yield
        finally:
            if helper:
                helper.terminate()
                helper.wait(timeout=5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", nargs="?", type=lab.address)
    parser.add_argument("--check", action="store_true", help="show local prerequisites, optionally check a running library")
    parser.add_argument("--key", type=Path)
    parser.add_argument("--port", type=int, default=8844)
    parser.add_argument("--lodestar", type=int, default=8780)
    parser.add_argument("--pkg", type=Path, default=lab.DEFAULT_PKG)
    parser.add_argument("--out", type=Path, default=lab.HOME / "caliza-lab-runs")
    parser.add_argument("--duration", type=int, default=60, help="seconds per game")
    parser.add_argument("--capture", type=int, default=5, help="image interval in seconds")
    parser.add_argument("--minutes", type=int, default=120, help="stop starting new tests after this long")
    parser.add_argument("--live", action="store_true")
    parser.add_argument("--probe-start", action="store_true", help="try Start once on a non-black static title screen")
    parser.add_argument("--standby", action="store_true", help="request rest at the end of a completed queue")
    parser.add_argument("--manual", action="store_true", help="already in the Lab library, without paired relaunch")
    parser.add_argument("--deploy", action="store_true", help="install and start before testing")
    parser.add_argument("--resume", type=Path, help="resume a private session directory")
    select = parser.add_mutually_exclusive_group()
    select.add_argument("--game", action="append", help="select by serial or ID, default is all games")
    select.add_argument("--plan", type=Path, help="JSON list of games, slots, cards and routes")
    candidate = parser.add_mutually_exclusive_group()
    candidate.add_argument("--auto-fix", action="store_true", help="build and retest a bounded fix for repeatable black output")
    candidate.add_argument("--candidate", help="full trusted local commit to build, install and compare")
    parser.set_defaults(install_timeout=180, boot_timeout=90, save_slot=None)
    args = parser.parse_args()
    if not (1 <= args.minutes <= 720 and 1 <= args.capture and 3*args.capture <= args.duration <= 3600
            and 8844 <= args.port <= 8851 and 1 <= args.lodestar <= 65535):
        parser.error("invalid duration, capture interval, budget or port")
    if args.candidate and not re.fullmatch("[0-9a-f]{40}", args.candidate):
        parser.error("use an exact trusted local commit")
    if args.manual and (args.standby or args.deploy or args.candidate or args.auto_fix):
        parser.error("manual mode cannot install, relaunch or request standby")
    if args.resume and (args.game or args.plan or args.deploy):
        parser.error("resume uses its saved game queue")
    if args.auto_fix and not (args.resume or args.plan):
        parser.error("automatic trials require a pinned scene plan")
    info = local_check(args.pkg)
    if args.check:
        if args.host:
            c = lab.Console(args)
            s = c.wait_menu(info["package"]["build"], timeout=8)
            info.update(supervised=s.get("lab_protocol") == 2, games=len(c.catalog(s["build"])))
        print(json.dumps(info, indent=2))
        return 0
    if not args.host:
        parser.error("supply the PS4 private address or use --check")
    if not args.manual and not (info["waker"] and info["pairing_file"]):
        raise lab.LabError("no paired title control. Pair once or open Lab and use --manual")
    plan = json.loads(args.plan.read_text()) if args.plan else [{"game": g} for g in args.game] if args.game else None
    if args.plan and plan is None:
        parser.error("empty plan")
    os.umask(0o077)
    args.out.mkdir(mode=0o700, parents=True, exist_ok=True)
    lock_dir = Path.home() / ".config/caliza-lab"
    lock_dir.mkdir(mode=0o700, parents=True, exist_ok=True)
    with awake(args.host, lock_dir):
        root = (args.resume or Path(tempfile.mkdtemp(prefix="gym-", dir=args.out))).resolve()
        print("Private evidence", root, flush=True)
        gym = Gym(lab.Console(args), root, info["package"])
        gym.state["options"] = dict(auto_fix=args.auto_fix, candidate=args.candidate, manual=args.manual,
                                     probe_start=args.probe_start)
        signal.signal(signal.SIGTERM, lambda *_: sys.exit(130))
        try:
            return gym.run(plan)
        except ERRORS as error:
            lab.save(root / "interruption.json", {"time": time.time(), "error": str(error)})
            raise


if __name__ == "__main__":
    try:
        sys.exit(main())
    except ERRORS as exc:
        sys.exit(f"Caliza Gym: {exc}")
