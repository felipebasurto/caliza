#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Package the matching computer-side Lab client from clean tracked sources."""
from pathlib import Path
import subprocess
import sys
import zipfile

from caliza_lab import package

root = Path(__file__).resolve().parents[2]
pkg = Path(sys.argv[1])
meta, _ = package(pkg)
commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
if meta["build"] != "caliza-" + commit or subprocess.check_output(["git", "status", "--porcelain"], cwd=root):
    sys.exit("use the clean checkout matching the PKG")
with zipfile.ZipFile(sys.argv[2], "x", zipfile.ZIP_DEFLATED) as out:
    for name in ("ps4/tools/caliza_agent.py", "ps4/tools/caliza_lab.py", "ps4/AGENT-QUICKSTART.md", "COPYING.GPLv3"):
        out.write(root / name, Path(name).name)
    out.writestr("BUILD.txt", meta["build"] + "\n")
