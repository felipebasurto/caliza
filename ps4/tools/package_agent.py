#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bundle the PS4 package and matching computer controls from the same revision."""
import hashlib
import io
from pathlib import Path
import subprocess
import sys
import zipfile

from caliza_lab import package

root = Path(__file__).resolve().parents[2]
meta, pkg = package(Path(sys.argv[1]))
commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
if meta["build"] != "caliza-" + commit or subprocess.check_output(["git", "status", "--porcelain"], cwd=root):
    sys.exit("use the clean checkout matching the PKG")
app = io.BytesIO()
with zipfile.ZipFile(app, "w", zipfile.ZIP_DEFLATED) as client:
    for name in ("caliza_agent.py", "caliza_lab.py"):
        client.write(root / "ps4/tools" / name, name)
    client.writestr("__main__.py", f'import caliza_agent as app\napp.PINNED_BUILD = "{meta["build"]}"\napp.cli()\n')
with zipfile.ZipFile(sys.argv[2], "x", zipfile.ZIP_DEFLATED) as out:
    out.writestr("Caliza.pkg", pkg)
    out.writestr("caliza.pyz", app.getvalue())
    out.write(root / "ps4/CONTROL.md", "README.md")
    out.write(root / "CHANGELOG.md", "CHANGELOG.md")
    out.write(root / "COPYING.GPLv3", "COPYING.GPLv3")
    out.writestr("SHA256SUMS.txt", f'{meta["sha256"]}  Caliza.pkg\n{hashlib.sha256(app.getvalue()).hexdigest()}  caliza.pyz\n')
