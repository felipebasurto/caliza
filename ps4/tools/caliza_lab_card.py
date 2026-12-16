#!/usr/bin/env python3
# /// script
# requires-python = ">=3.9"
# dependencies = ["mymc-py @ git+https://github.com/G4brym/mymc-py.git@0b9380399447f722e93461b440cbc480699ea05c"]
# ///
# SPDX-License-Identifier: GPL-3.0-or-later
"""Inspect PS2 saves, or apply a game's known byte edits to a NEW card image."""
import argparse
from contextlib import closing
import hashlib
import io
import json
import os
from pathlib import Path
import sys

import mymc_py
from mymc_py.ps2mc import ps2mc
from caliza_lab import LabError, validate_card


def files(card, parent=b"/"):
    with closing(card.dir_open(parent)) as directory:
        for i in range(2, len(directory)):
            entry = directory[i]
            if not entry[0] & mymc_py.DF_EXISTS:
                continue
            name = parent + entry[8]
            if entry[0] & mymc_py.DF_FILE:
                yield name
            elif parent == b"/" and entry[0] & mymc_py.DF_DIR:
                yield from files(card, name + b"/")


def contents(card, name):
    with closing(card.open(name, "rb")) as source:
        return source.read()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def patch(data, recipe):
    if digest(data) != recipe["sha256"] or not recipe["edits"]:
        raise LabError("wrong save SHA-256 or empty recipe")
    out = bytearray(data)
    end = 0
    for change in recipe["edits"]:
        pos = change["offset"]
        before, after = bytes.fromhex(change["before"]), bytes.fromhex(change["after"])
        if (type(pos) is not int or pos < end or not before or len(before) != len(after)
                or data[pos:pos + len(before)] != before):
            raise LabError("overlapping, out-of-order or mismatched save edit")
        end = pos + len(before)
        out[pos:end] = after
    return bytes(out)


def edit(image, recipe=None):
    validate_card(image)
    buf = io.BytesIO(image)
    with closing(ps2mc(buf, False)) as card:
        if not card.check():
            raise LabError("card filesystem check failed")
        names = list(files(card))
        hashes = {n.decode("latin-1"): digest(contents(card, n)) for n in names}
        if recipe is None:
            return hashes
        name = recipe["file"].encode("latin-1")
        if names.count(name) != 1:
            raise LabError("unknown or ambiguous save file")
        changed = patch(contents(card, name), recipe)
        with closing(card.open(name, "r+b")) as target:
            target.write(changed)
    result = buf.getvalue()
    hashes[recipe["file"]] = digest(changed)
    if edit(result) != hashes:
        raise LabError("edited card failed verification")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("card", type=Path)
    parser.add_argument("--recipe", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if bool(args.recipe) != bool(args.out):
        parser.error("use --recipe with --out")
    with args.card.open("rb") as f:
        image = f.read(16 * 2048 * 528 + 1)
    if not args.recipe:
        print(json.dumps(edit(image), indent=2))
        return
    result = edit(image, json.loads(args.recipe.read_text()))
    with args.out.open("xb") as f:
        os.fchmod(f.fileno(), 0o600)
        f.write(result)
    print(json.dumps({"path": str(args.out.resolve()), "sha256": digest(result)}))


if __name__ == "__main__":
    try:
        main()
    except (LabError, ValueError, KeyError, TypeError, OSError) as exc:
        sys.exit(f"Caliza Lab card: {exc}")
