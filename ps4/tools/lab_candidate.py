# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a versioned test PKG from a local commit in a disposable checkout."""
import fcntl
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from caliza_lab import DEFAULT_PKG, HOME, LabError, package

ROOT = Path(__file__).resolve().parents[2]
PGS = "6673f9efd27698f9dcc91bab8fe81c7a2f56f551"
PGS_DIGEST = "d438b8c9cc77522119a0236da2c8a0862590adf5d8226dc44e610462eb637c87"
SERIAL = re.compile(r"[A-Z]{4}-[0-9]{5}")


def renderer():
    root = HOME / "caliza-lab-tools" / ("pgs-" + PGS[:7])
    h = hashlib.sha256()
    for p in sorted(root.rglob("*")):
        if ".git" not in p.parts and p.is_file():
            h.update(str(p.relative_to(root)).encode() + b"\0" + hashlib.sha256(p.read_bytes()).digest())
    if h.hexdigest() != PGS_DIGEST:
        raise LabError(f"missing or changed pinned paraLLEl-GS source tree at {root}")
    return root


def specialize(source, serials):
    marker = "\t(void)serial;\n\treturn false;"
    if not serials or any(not SERIAL.fullmatch(s) for s in serials) or source.count(marker) != 1:
        raise LabError("cannot specialize this Lab source or serial")
    tests = " ||\n\t\t".join(f'serial == "{item}"' for item in sorted(set(serials)))
    return source.replace(marker, "\treturn " + tests + ";")


def git(root, *args):
    return subprocess.check_output(["git", "-C", str(root), *args], text=True, timeout=90).strip()


def prepare(work, commit, out, serials):
    git(ROOT, "clone", "--local", "--quiet", "--no-checkout", str(ROOT), str(work))
    git(work, "checkout", "--detach", "--quiet", commit)
    if serials:
        header = work / "caliza/core/lab_trials.h"
        header.write_text(specialize(header.read_text(), serials))
        git(work, "add", "caliza/core/lab_trials.h")
        git(work, "commit", "--quiet", "-m", "Trial of verified paraLLEl-GS settings for " + ", ".join(sorted(serials)))
        (out / "trial.patch").write_text(git(work, "format-patch", "--stdout", "-1") + "\n")
        git(work, "bundle", "create", str(out / "trial.bundle"), "HEAD", "^" + commit)
    actual = git(work, "rev-parse", "HEAD")
    return actual


def build(commit, version, out, serials=()):
    if not re.fullmatch("[0-9a-f]{40}", commit) or not re.fullmatch(r"[0-9]{2}\.[0-9]{2}", version):
        raise LabError("expected exact local commit and XX.YY package version")
    if git(ROOT, "rev-parse", "--verify", commit + "^{commit}") != commit:
        raise LabError("commit unavailable")
    pgs = renderer()
    out.mkdir(mode=0o700, parents=True, exist_ok=False)
    out = out.resolve()
    if shutil.disk_usage(out).free < 2 * 1024**3:
        raise LabError("less than 2 GiB available for the PS4 build")
    env = dict(os.environ, CALIZA_LAB="1", CALIZA_PS4_VERSION=version, PGS_SRC=str(pgs),
               CALIZA_PGS_COMMIT=PGS, CALIZA_PS4_HOST_OUT=str(out), USE_CCACHE="0",
               # Keep experimental objects and staged packages out of the regular Lab build.
               CALIZA_PS4_BUILD_VOLUME="caliza-gym-arm64", PYTHONDONTWRITEBYTECODE="1")
    for key in ("CALIZA_BUILD_COMMIT", "CALIZA_PS4_BIOS_DIR", "PS4_ALLOW_UNRESOLVED_IMPORTS", "PS4_ALLOW_PS5_IMPORTS"):
        env.pop(key, None)
    with (HOME / "caliza-lab-tools/build.lock").open("a") as lock, tempfile.TemporaryDirectory() as tmp:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        work = Path(tmp) / "src"
        actual = prepare(work, commit, out, serials)
        # Fresh checkout timestamps invalidate objects from earlier trials.
        env["CALIZA_TEST_OUT"] = str(Path(tmp) / "host")
        if git(work, "status", "--porcelain"):
            raise LabError("candidate checkout is not clean")
        with (out / "build.log").open("w") as log:
            for cmd in (["bash", "tests/caliza/run-all.sh"], ["python3", "tests/caliza/audit_feature_parity.py"],
                        ["bash", "ps4/tools/run-host-tests.sh", str(Path(tmp) / "tests")],
                        ["bash", "ps4/build-ps4-mac-arm64.sh", "package"]):
                subprocess.run(cmd, check=True, env=env, cwd=work, stdout=log, stderr=subprocess.STDOUT, timeout=2400)
        pkg = out / DEFAULT_PKG.name
        meta, _ = package(pkg)
        if meta["build"] != "caliza-" + actual or meta["version"] != version:
            raise LabError("candidate build identity mismatch")
        return pkg
