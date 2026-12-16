# SPDX-License-Identifier: GPL-3.0-or-later
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import caliza_gym as gym
import caliza_lab as lab
import lab_candidate

GAME = dict(id="catalog-disc", title="Game", serial="TEST-12345")
META = dict(build="caliza-"+"a"*40, sha256="b"*64, version="00.10")


class GymTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.c = Mock(host="192.168.1.25", args=SimpleNamespace(
            duration=30, capture=5, minutes=40, manual=False, port=8844, resume=None, deploy=False,
            candidate=None, auto_fix=False, standby=False))
        self.c.catalog.return_value = [GAME]
        self.c.wait_menu.return_value = {"lab_protocol": 2}
        self.gym = gym.Gym(self.c, self.root, META)
        self.run = dict(session="before", run="unique", profile="gym")
        sleeper = patch.object(gym.time, "sleep")
        sleeper.start()
        self.addCleanup(sleeper.stop)
        # These tiny fixtures never store real screenshots or install a PKG.
        disk = patch.object(gym.shutil, "disk_usage", return_value=SimpleNamespace(free=1024**3))
        self.space = disk.start().return_value
        self.addCleanup(disk.stop)

    def test_low_disk_stops_before_launch(self):
        self.space.free = 512 * 1024**2 - 1
        with self.assertRaisesRegex(lab.LabError, "disk budget"):
            self.gym.run(None)
        self.c.test.assert_not_called()
        self.c.deploy.assert_not_called()

    def test_select(self):
        self.assertEqual(gym.cases([GAME], None)[0]["game"], GAME)
        for plan in ([], [{"game": "unknown"}], [{"game": GAME["id"], "slot": 1}],
                     [{"game": GAME["id"], "steps": [{"at": 0, "ms": 99999}]}]):
            with self.assertRaises(lab.LabError):
                gym.cases([GAME], plan)
        with self.assertRaises(lab.LabError):
            gym.cases([GAME, GAME], [{"game": GAME["serial"]}])

    def test_recover_only_our_session(self):
        self.c.status.return_value = dict(mode="game", owned=True, session="before", run="other", supervision="gym")
        with self.assertRaises(lab.LabError):
            self.gym.recover(self.run, self.root)
        self.c.wake.assert_not_called()
        self.c.send.assert_not_called()
        self.c.status.return_value["run"] = "unique"
        self.assertEqual(self.gym.recover(self.run, self.root), "watchdog")
        self.c.send.assert_called_once_with("return", "return-to-library")
        self.c.wait_menu.assert_called_with(META["build"], "before", 100)

    def test_relaunch_is_bounded_and_checks_install(self):
        self.c.status.side_effect = ConnectionRefusedError()
        with patch.object(lab, "installed", return_value="wrong"), self.assertRaises(lab.LabError):
            self.gym.recover(self.run, self.root)
        self.c.wake.assert_not_called()
        with patch.object(lab, "installed", return_value=META["sha256"]), patch.object(lab, "request", return_value=b"log"):
            self.gym.state["relaunches"] = 2
            self.assertEqual(self.gym.recover(self.run, self.root), "relaunch")
            self.c.wake.assert_called_once_with("start", lab.TITLE)
            with self.assertRaises(lab.LabError):
                self.gym.recover(self.run, self.root)
            self.c.wake.assert_called_once()

    def fixture(self, game, build, steps, folder):
        folder.mkdir()
        (folder / "boot.log").write_text("running\n")
        images = []
        black = self.c.supervision == "gym"
        for i in range(3):
            rgb = bytes(6) if black else bytes([45+i, 18, 30, 240, 0, 0])
            grid = lab.grid(b"P6\n2 1\n255\n"+rgb)
            images.append(dict(grid=grid, seconds=i*5, dark=black, sha256=str(i)))
        return dict(game=game, build=build, samples=[dict(owned=True, elf_crc="1234ABCD", pgs=True)],
                    library_ready=True, images=images, inputs=[], verdict="dark_samples" if black else "boot_progress",
                    loaded={"slot": 2}, card_sha256="hash" if self.c.args.auto_fix else None, counter_hz=50)

    def test_black_trial_and_resume(self):
        self.c.test.side_effect = self.fixture
        self.assertEqual(self.gym.run(None), 1)
        self.assertEqual(self.c.test.call_count, 2)
        base, trial = self.gym.state["records"]
        self.assertIn("black_tail", base["issues"])
        self.assertFalse(trial["issues"])
        self.assertTrue(trial["comparison"]["review"])
        self.assertFalse(gym.eligible({"slot": None}, base, trial))
        self.c.args.resume = self.root
        self.gym.run(None)
        self.assertEqual(self.c.test.call_count, 2)
        self.c.args.duration = 90
        with self.assertRaises(lab.LabError):
            gym.Gym(self.c, self.root, META).run(None)

    def test_double_reproduction_and_candidate(self):
        self.c.test.side_effect = self.fixture
        self.c.args.auto_fix = True
        job = dict(game=GAME, slot=2, crc="1234ABCD", card_sha256="hash", steps=[])
        self.gym.baseline(0, job)
        self.assertEqual(self.gym.state["fixes"], ["TEST-12345"])
        self.assertEqual(self.c.test.call_count, 4)
        candidate = dict(META, build="caliza-"+"c"*40, version="00.11")
        with patch.object(lab_candidate, "build") as build, patch.object(lab, "package", return_value=(candidate, b"pkg")):
            self.gym.candidate([job])
            build.assert_called_once_with("a"*40, "00.11", self.root / "candidate", ["TEST-12345"])
        self.c.deploy.assert_called_once_with(candidate, b"pkg")
        self.assertEqual(self.c.test.call_count, 5)
        self.assertEqual(self.c.supervision, "gym")
        self.assertEqual(self.c.expected_profile, "compat")
        self.assertIn("black_tail", self.gym.state["records"][-1]["issues"])

    def test_failed_logs_and_bad_evidence(self):
        self.c.supervision = "compat"
        folder = self.root / "case"
        r = self.fixture(GAME, META["build"], [], folder)
        r["profile"] = "gym"
        (folder / "stderr.log").write_bytes(b"VK_ERROR_DEVICE_LOST\n")
        self.assertIn("renderer_or_crash_log", gym.assess(folder, r)["issues"])
        self.assertEqual(gym.compare(self.root, {"crc": "1"}, {"crc": "2"}), {"comparable": False})

    def test_auto_fix_rejects_mistimed_evidence(self):
        self.c.test.side_effect = self.fixture
        self.c.args.auto_fix = True
        job = dict(game=GAME, slot=2, crc="1234ABCD", card_sha256="hash", steps=[])
        failed = self.gym.run_one(0, job, "gym", "base")
        trial = self.gym.run_one(0, job, "compat", "compat")
        path = self.root / trial["folder"] / "result.json"
        result = json.loads(path.read_text())
        result["images"].append(dict(result["images"][-1], seconds=15))
        lab.save(path, result)
        trial["comparison"] = gym.compare(self.root, failed, trial)
        self.assertTrue(trial["comparison"]["comparable"])
        self.assertFalse(gym.eligible(job, failed, trial))
        for record, delay in [(failed, 1), (trial, 4)]:
            path = self.root / record["folder"] / "result.json"
            result = json.loads(path.read_text())
            result["inputs"] = [[delay, "start"]]
            lab.save(path, result)
        self.assertFalse(gym.compare(self.root, failed, trial)["comparable"])

    def test_specialization_only_accepts_serials(self):
        source = (lab_candidate.ROOT / "caliza/core/lab_trials.h").read_text()
        with self.assertRaises(lab.LabError):
            lab_candidate.specialize(source, ['a"; return true;'])
        if "(void)serial;" in source:
            self.assertIn('serial == "TEST-12345"', lab_candidate.specialize(source, ["TEST-12345"]))


if __name__ == "__main__":
    unittest.main()
