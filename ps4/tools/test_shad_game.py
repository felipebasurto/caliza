# SPDX-License-Identifier: GPL-3.0-or-later
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import shad_game as game


class GameTests(unittest.TestCase):
    @patch("shad_game.shutil.disk_usage")
    def test_space_for_copy(self, usage):
        usage.return_value.free = 700 << 20
        game.check_space(Path("."), 100 << 20)
        with self.assertRaises(ValueError):
            game.check_space(Path("."), 200 << 20)

    def test_plan_and_bounds(self):
        self.assertEqual(game.plan(120, 45, True, ".iso", ["1:12:cross", "10:20:start"], False),
                         "120 45 1 1 2\n1 12 16384\n10 20 8\n")
        script = game.plan(2680, 30, False, ".chd", [], True)
        self.assertTrue(script.startswith("2680 30 0 0 20\n180 191 16384\n270 281 8\n"))
        self.assertTrue(script.endswith("1960 2680 16384\n"))
        for frames, stride, suffix, presses in ((0, 1, ".iso", []), (500, 0, ".bin", []),
                (301, 1, ".chd", []), (30, 30, ".cue", []), (300, 30, ".chd", ["1:301:cross"]),
                (30, 30, ".bin", ["10:11:bad"]), (300, 30, ".iso", ["1:5:start"] * 257)):
            with self.assertRaises(ValueError):
                game.plan(frames, stride, True, suffix, presses, False)

    @patch("shad_game.check_space")
    def test_capture_ignores_alpha_and_rejects_truncation(self, _space):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            raw = root / "frame-000030.rgba"
            line = b"log [shad-game] frame=30 width=2 height=1 crc=a9908033 vsync=32 shown=20 pad=4000"
            raw.write_bytes(bytes(7))
            with self.assertRaises(ValueError):
                game.collect(line, root, root)
            raw.write_bytes(bytes(7) + b"\xff")
            self.assertFalse(game.collect(line, root, root)["varied"])
            raw.write_bytes(b"\xff" + bytes(7))
            frame = game.collect(line, root, root)
            self.assertTrue(frame["varied"])
            self.assertEqual(frame["pad"], 0x4000)
            self.assertTrue(raw.with_suffix(".png").read_bytes().startswith(b"\x89PNG"))

    def test_proof(self):
        log = (b"[shad-game] begin\n[shad-game] init=0 \n"
               b"[shad-game] disc=SLES-50120 crc=a9908033 elf=cdrom0:\\SLES_501.20;1\n[shad-game] complete\n")
        samples = [dict(frame=n, vsync=n, shown=n-2, crc="a9908033", varied=True, rgb_sha256=str(n))
                   for n in (30, 60, 75)]
        def check(data=log, status=0, captures=samples):
            return game.validate(data, status, captures, 75, 30, True, True)
        self.assertEqual(check()["distinct_images"], 3)
        for bad in (log + b"<Critical>", log + log, log.replace(b"complete", b""),
                    log.replace(b"a9908033", b"00000000"), log.replace(b"SLES", b"SLUS")):
            with self.assertRaises(ValueError):
                check(bad)
        with self.assertRaises(ValueError):
            check(status=-4)
        for change in (dict(crc="00000000"), dict(crc="abcd1234"), dict(varied=False),
                       dict(shown=1), dict(vsync=3)):
            with self.assertRaises(ValueError):
                check(captures=[{**s, **change} for s in samples])
        with self.assertRaises(ValueError):
            check(captures=samples[1:])


if __name__ == "__main__":
    unittest.main()
