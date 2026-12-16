# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import contextlib
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import calizactl as ctl


class CommandTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for ctx in (patch.object(ctl, "CONFIG", self.root / "settings"), patch.dict(os.environ, PS4_HOST=""),
                    patch.object(Path, "home", return_value=self.root)):
            ctx.start()
            self.addCleanup(ctx.stop)

    def invoke(self, *args):
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(ctl.main(args), 0)
        return json.loads(out.getvalue())

    def test_profile(self):
        bios, disc = self.root / "bios.bin", self.root / "racing game.CHD"
        with bios.open("wb") as stream:
            stream.truncate(4 << 20)
        disc.touch()
        self.invoke("add", "race", "--bios", str(bios), "--disc", str(disc))
        self.assertEqual(ctl.profile("race").stat().st_mode & 0o777, 0o600)
        self.assertEqual(self.invoke("list"), [dict(game="race", available=True, renderer="pgs")])
        with patch.object(ctl.shad_game, "main", return_value=0) as start:
            ctl.main(["launch", "race", "--race", "--no-video"])
            start.assert_called_once_with(["--bios", str(bios.resolve()), "--disc", str(disc.resolve()),
                                           "--renderer", "pgs", "--race", "--no-video"])
        def boot(args, folder, report):
            self.assertTrue(args.rumble and args.no_video)
            self.assertEqual((args.renderer, args.frames), ("pgs", 3000))
            report.update(serial="SLES-50120", crc="a9908033")

        with patch.object(ctl.shad_game, "run", side_effect=boot) as run, patch.object(os, "umask"), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(ctl.main(["launch", "race", "--race", "--no-video", "--out", str(self.root)]), 0)
            run.assert_called_once()
        disc.unlink()
        self.assertFalse(self.invoke("list")[0]["available"])
        with self.assertRaises(argparse.ArgumentTypeError):
            ctl.profile("../escape")

    def test_connect_requires_verified_status(self):
        host = "192.168.1.15"
        with patch.object(ctl.lab, "pair") as pair, patch.object(ctl.lab, "main", return_value=1) as main:
            self.assertEqual(ctl.main(["connect", host, "--pair"]), 1)
            pair.assert_called_once()
            self.assertFalse((ctl.CONFIG / "console.json").exists())
            main.return_value = 0
            self.assertEqual(ctl.main(["connect", host, "--pair"]), 0)
            main.assert_called_with([host, "status"])
            self.assertEqual(ctl.console_host(), host)
            self.assertEqual(ctl.main(["ps4", "launch", "GAME", "--load-slot", "2"]), 0)
            main.assert_called_with([host, "launch", "--game", "GAME", "--load-slot", "2"])

    def test_launch_restores_owned_run_without_returning(self):
        run = "a" * 64
        game = dict(id="disk-1", serial="SLES-50120")
        sample = dict(build="test", session="abc", run=run, mode="game", owned=True,
                      vm_running=True, elf_crc="A9908033", frames=6, shelf_frames=0, failure="")
        calls = []

        def catalog(console, build):
            console.session = "abc"
            return [game]

        def api(console, action, body=None, raw=False):
            calls.append((action, body, console.run))
            return {"launch": {"accepted": True}, "status": sample, "load": {"accepted": True, "id": 5},
                    "checkpoint": {"id": 5, "pending": False, "error": ""}}[action]

        with patch.dict(os.environ, PS4_HOST="192.168.0.2"), patch.object(ctl.lab.secrets, "token_hex", return_value=run), \
                patch.object(ctl.lab, "package", return_value=({"build": "test"}, b"")), \
                patch.object(ctl.lab.Console, "catalog", catalog), patch.object(ctl.lab.Console, "api", api), \
                patch.object(ctl.lab.time, "sleep"):
            args = ["ps4", "launch", game["serial"], "--load-slot", "2"]
            result = self.invoke(*args)
            self.assertEqual(result["loaded"]["slot"], 2)
            self.assertEqual(result["run"], run)
            self.assertEqual(calls, [(a, b, run) for a, b in (("launch", "disk-1"), ("status", None),
                                                              ("load", "2"), ("checkpoint", None), ("status", None))])
            calls.clear()
            with patch.object(ctl.lab.Console, "checkpoint", side_effect=lambda *a: sample.update(owned=False)):
                with self.assertRaisesRegex(ctl.lab.LabError, "changed during checkpoint restore"):
                    self.invoke(*args)
            sample["owned"] = True
            sample["run"] = "b" * 64
            calls.clear()
            with self.assertRaises(ctl.lab.LabError):
                self.invoke(*args)
            self.assertEqual([x[0] for x in calls], ["launch", "status"])


if __name__ == "__main__":
    unittest.main()
