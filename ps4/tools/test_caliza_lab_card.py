# SPDX-License-Identifier: GPL-3.0-or-later
"""Optional integration test with the same mymc-py dependency as caliza_lab_card.py."""
import tempfile
from pathlib import Path
import unittest

try:
    from mymc_py.builder import build_card
    from caliza_lab_card import edit, digest, LabError
except ModuleNotFoundError as e:
    if e.name != "mymc_py":
        raise
    raise unittest.SkipTest("optional mymc-py dependency unavailable") from e


class CardTests(unittest.TestCase):
    def test_patch_copy_across_cluster_boundary(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            folder = root / "saves" / "TEST"
            folder.mkdir(parents=True)
            data = bytes(1023) + b"ab" + bytes(31)
            (folder / "progress").write_bytes(data)
            (folder / "other").write_bytes(b"untouched")
            build_card(str(folder.parent), str(root / "test.ps2"), size_mb=8)
            image = (root / "test.ps2").read_bytes()
            listing = edit(image)
            recipe = dict(file="/TEST/progress", sha256=digest(data),
                          edits=[dict(offset=1023, before="6162", after="6364")])
            result = edit(image, recipe)
            self.assertEqual(edit(result), dict(listing, **{recipe["file"]: digest(data.replace(b"ab", b"cd"))}))
            self.assertEqual(image, (root / "test.ps2").read_bytes())
            with self.assertRaises(LabError):
                edit(result, recipe)
            recipe["edits"][0]["offset"] += 1
            with self.assertRaises(LabError):
                edit(image, recipe)


if __name__ == "__main__":
    unittest.main()
