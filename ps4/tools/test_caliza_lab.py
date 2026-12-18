# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib
import json
from pathlib import Path
from types import SimpleNamespace
import tempfile
import unittest
from unittest.mock import patch

import caliza_lab as lab


class LabTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.args = SimpleNamespace(host="192.168.1.2", port=8844, key=self.root / "key", lodestar=8780,
                                    duration=1, boot_timeout=10, crc=None, capture=0, install_timeout=10,
                                    save_slot=None, load_slot=None, live=False, card=None)
        self.console = lab.Console(self.args)
        self.console.session = "first"
        self.console.run = "test"
        self.build = "caliza-" + "a" * 40
        self.clock = 0

    def advance(self, amount):
        self.clock += amount

    def sample(self, frames, **kwargs):
        s = dict(mode="game", owned=True, session="first", run="test", build=self.build, frames=frames,
                 shelf_frames=12, vm_running=True, elf_crc="12345678", game_sequence=1, failure="")
        return dict(s, **kwargs)

    def observe(self, samples):
        result = dict(samples=[], inputs=[], images=[])
        with patch.object(lab.time, "sleep", self.advance), patch.object(lab.time, "monotonic", lambda: self.clock), \
                patch.object(self.console, "api", side_effect=samples):
            return self.console.observe(self.build, [], result, self.root)

    def test_requires_continuous_progress(self):
        self.assertEqual(self.observe([self.sample(0, elf_crc="00000000"), self.sample(1), self.sample(2),
                                       self.sample(2), self.sample(3), self.sample(4)]), "boot_progress")
        self.assertEqual(self.clock, 2.5)
        with self.assertRaisesRegex(lab.LabError, "stalled"):
            self.observe([self.sample(2)] * 15)

    def test_ee_profile_is_launch_scoped(self):
        self.args.profile_ee = True
        self.args.key.write_text("a" * 64)
        with patch.object(lab, "request", return_value=self.sample(12)) as request:
            for action in ("launch", "launch-card"):
                self.console.api(action, "disk")
                self.assertEqual(request.call_args.args[3]["X-Caliza-Profile-EE"], "1")
            with self.assertRaisesRegex(lab.LabError, "acknowledge"):
                self.console.status()
            self.assertNotIn("X-Caliza-Profile-EE", request.call_args.args[3])
            request.return_value = self.sample(13, profile_ee_requested=True)
            self.assertTrue(self.console.status()["profile_ee_requested"])

    def test_size_only_rules_out_old_package(self):
        with patch.object(lab, "ftp") as connect:
            ftp = connect.return_value.__enter__.return_value
            ftp.size.return_value = 10
            self.assertIsNone(lab.installed(self.args.host, 3))
            ftp.retrbinary.assert_not_called()
            ftp.retrbinary.side_effect = lambda cmd, callback, **kw: callback(b"pkg")
            ftp.size.return_value = 3
            digest = hashlib.sha256(b"pkg").hexdigest()
            self.assertEqual(lab.installed(self.args.host, 3), digest)
            ftp.size.side_effect = lab.ftplib.error_perm("502 unsupported")
            self.assertEqual(lab.installed(self.args.host, 3), digest)

    def test_probe_start_only_once_on_lit_static_images(self):
        self.args.probe_start = True
        self.args.capture, self.args.duration = 5, 16
        for dark in (True, False):
            self.clock = 0
            with patch.object(self.console, "capture", return_value=dict(sha256="same", dark=dark)), \
                    patch.object(self.console, "send") as send:
                self.observe([self.sample(i) for i in range(40)])
            if dark:
                send.assert_not_called()
            else:
                send.assert_called_once_with("pad", "8 128 128 128 128 120")

    def test_frame_conflict_does_not_disable_future_captures(self):
        self.args.duration, self.args.capture = 2, 1
        conflict = lab.Refused("frame", 409, "checkpoint active")
        with patch.object(self.console, "capture", side_effect=[
                conflict, dict(sha256="one", dark=False), dict(sha256="two", dark=False)]) as capture:
            self.assertEqual(self.observe([self.sample(i) for i in range(6)]), "boot_progress")
            self.assertEqual(capture.call_count, 3)
        with patch.object(self.console, "capture", side_effect=conflict) as capture:
            with self.assertRaisesRegex(lab.LabError, "launch changed"):
                self.observe([self.sample(1), self.sample(2, run="other")])
            self.assertEqual(capture.call_count, 1)

    def test_post_load_scanout_retry(self):
        self.args.duration, self.args.capture = 2, 1
        for message, count in (("renderer returned no image", 2), ("offline", 1)):
            result = dict(samples=[], inputs=[], images=[], loaded={"slot": 3})
            with patch.object(lab.time, "sleep", self.advance), patch.object(lab.time, "monotonic", lambda: self.clock), \
                    patch.object(self.console, "api", side_effect=[self.sample(i) for i in range(6)]), \
                    patch.object(self.console, "capture", side_effect=lab.Refused("frame", 503, message)) as capture:
                self.console.observe(self.build, [], result, self.root)
                self.assertEqual(capture.call_count, count)
                self.assertIn(message, result["image_error"])

    def test_scanout_recovery_keeps_diagnostic(self):
        self.args.duration, self.args.capture = 2, 1
        result = dict(samples=[], inputs=[], images=[], loaded={"slot": 3})
        with patch.object(lab.time, "sleep", self.advance), patch.object(lab.time, "monotonic", lambda: self.clock), \
                patch.object(self.console, "api", side_effect=[self.sample(i) for i in range(6)]), \
                patch.object(self.console, "capture", side_effect=[
                    lab.Refused("frame", 503, "renderer returned no image"),
                    dict(sha256="one", dark=False), dict(sha256="two", dark=False)]):
            self.assertEqual(self.console.observe(self.build, [], result, self.root), "boot_progress")
            self.assertNotIn("image_error", result)
            self.assertIn("503", result["initial_scanout_error"])
            self.assertEqual(len(result["images"]), 2)

    def test_identity_failures(self):
        for changed in [dict(session="other"), dict(run="other"), dict(owned=False), dict(build="other"),
                        dict(elf_crc="ABCD1234"), dict(game_sequence=2), dict(vm_running=False), dict(frames=1)]:
            with self.subTest(changed=changed), self.assertRaises(lab.LabError):
                self.observe([self.sample(2), dict(self.sample(3), **changed)])

    def test_never_return_foreign_session(self):
        with patch.object(self.console, "wait_menu"), patch.object(self.console, "send") as send, \
                patch.object(self.console, "status", return_value=self.sample(12, session="other")):
            result = self.console.test({"id": "test"}, self.build, [], self.root / "out")
            self.assertFalse(result["library_ready"])
            self.assertEqual(result["verdict"], "inconclusive")
            send.assert_called_once_with("launch", "test")

    def test_frame_and_input(self):
        data, dark = lab.png(b"P6\n2 1\n255\n" + bytes(6))
        self.assertTrue(dark)
        self.assertTrue(data.startswith(b"\x89PNG"))
        with self.assertRaises(lab.LabError):
            lab.png(b"P6\n2 1\n255\n" + bytes(5))
        self.assertEqual(lab.script([dict(at=1, buttons=["start", "cross"])]), [(1, "16392 128 128 128 128 120")])
        with self.assertRaises(lab.LabError):
            lab.script([dict(at=0, ms=60000)])

    def test_fps_ignores_library_baseline_and_handles_split_windows(self):
        stats = lab.PresentationStats()
        line = (b"[threads] ee_busy_ms=998 gpu_busy_ms=-1 ee_waitgs_ms=1(3) "
                b"gpu_window_ms=1250 pres=24/2 ticker_cpu=3\n")
        self.assertEqual(list(stats.feed(line + line[:25])), [])
        self.assertEqual(list(stats.feed(line[25:])), [
            dict(present_fps=19.2, present_errors=2, window_ms=1250, ee_busy_ms=998,
                 gpu_busy_ms=None, ee_waitgs_ms=1, ee_waitvu_ms=None, ee_throttle_ms=None)])
        self.assertEqual(list(stats.feed(b"[threads] gpu_window_ms=0 pres=2/0\n"
                                         b"[threads] gpu_window_ms=1000 pres=2/\n")), [])

    def test_log_cursors_and_raw_bytes(self):
        chunk = b"a"*32768
        with patch.object(self.console, "api", side_effect=[b"0 32769\n"+chunk, b"0 0\n", b"0 1\n\xff",
                                                          b"32768 32770\nbc"]) as api:
            self.console.follow(lab.threading.Event(), self.root, live=False, once=True)
            self.assertEqual(api.call_args_list[3].args[0], "logs?source=boot&offset=32768")
            self.assertEqual((self.root / "boot.log").read_bytes(), chunk + b"b")
            self.assertEqual((self.root / "stderr.log").read_bytes(), b"\xff")
        with patch.object(self.console, "api", return_value=b"0 1\ny"):
            self.assertEqual(self.console.log_chunk("emu", 7), (0, 1, b"y"))
        for bad in (b"3 4\n", b"broken", b"0 5\nx", b"1 1\n"):
            with patch.object(self.console, "api", return_value=bad), self.assertRaises(lab.LabError):
                self.console.log_chunk("boot", 3)

    def test_checkpoint_roundtrip(self):
        self.args.load_slot, self.args.save_slot = 2, 3
        result = dict(samples=[], inputs=[], images=[])
        samples = [self.sample(17, elf_crc="00000000"), self.sample(21), dict(accepted=True, id=1),
                   dict(id=1, pending=True), dict(id=1, pending=False, error=""),
                   self.sample(1, game_sequence=2), dict(accepted=True), self.sample(30, game_sequence=2),
                   self.sample(61, game_sequence=2), dict(accepted=True, id=2), dict(id=2, pending=False, error="")]
        with patch.object(lab.time, "sleep", self.advance), patch.object(lab.time, "monotonic", lambda: self.clock), \
                patch.object(self.console, "api", side_effect=samples) as api:
            verdict = self.console.observe(self.build, lab.script([dict(at=0, buttons=["start"])]), result, self.root)
            self.assertEqual(verdict, "boot_progress")
            self.assertEqual(result["loaded"]["slot"], 2)
            self.assertEqual(result["saved"]["slot"], 3)
            self.assertEqual(result["counter_hz"], 60)
            self.assertEqual([c.args[0] for c in api.call_args_list],
                             ["status", "status", "load", "checkpoint", "checkpoint", "status",
                              "pad", "status", "status", "save", "checkpoint"])

    def test_rumble_grid_restore_boundary(self):
        for pgs in (True, False):
            with self.subTest(pgs=pgs):
                before = self.sample(999, elf_crc="A9908033", pgs=pgs)
                self.assertTrue(lab.warming_up_for_restore(before))
                self.assertFalse(lab.warming_up_for_restore(dict(before, frames=1000)))
                self.assertFalse(lab.warming_up_for_restore(dict(before, elf_crc="12345678")))

    def test_hit_run_launch_waits_for_graphics_before_restore(self):
        self.args.load_slot = 2
        early = self.sample(105, elf_crc="73E68475", pgs=True)
        ready = dict(early, frames=520)
        self.assertTrue(lab.warming_up_for_restore(dict(early, pgs=False)))
        self.assertFalse(lab.warming_up_for_restore(dict(ready, pgs=False)))
        self.assertTrue(lab.warming_up_for_restore(dict(early, elf_crc="0197EBD0", frames=179)))
        self.assertFalse(lab.warming_up_for_restore(dict(early, elf_crc="0197EBD0", frames=180)))
        self.assertFalse(lab.warming_up_for_restore(dict(early, elf_crc="12345678")))
        with patch.object(lab.secrets, "token_hex", return_value="test"), \
                patch.object(lab.time, "sleep", self.advance), patch.object(lab.time, "monotonic", lambda: self.clock), \
                patch.object(self.console, "api", side_effect=[dict(accepted=True), early, ready,
                             dict(accepted=True, id=1), dict(id=1, pending=False, error=""), ready]) as api:
            result = self.console.launch({"id": "game"}, self.build)
            self.assertEqual(result["loaded"]["slot"], 2)
            self.assertEqual([c.args[0] for c in api.call_args_list],
                             ["launch", "status", "status", "load", "checkpoint", "status"])

    def test_hit_run_restore_does_not_bypass_boot_timeout_or_ownership(self):
        self.args.load_slot, self.args.boot_timeout = 2, 1
        early = self.sample(105, elf_crc="73E68475", pgs=True)
        with self.assertRaisesRegex(lab.LabError, "boot timeout"):
            self.observe([early] * 6)
        with self.assertRaisesRegex(lab.LabError, "launch changed"):
            self.observe([early, dict(early, frames=520, run="other")])

    def test_checkpoint_ack_is_not_success(self):
        for state in (dict(id=2, pending=False, error=""), dict(id=1, pending=False, error="busy")):
            with patch.object(self.console, "api", side_effect=[dict(accepted=True, id=1), state]), \
                    patch.object(lab.time, "sleep", self.advance), self.assertRaises(lab.LabError):
                self.console.checkpoint("save", 2)

    def test_control_pinned_to_launch(self):
        self.args.run_id = "other"
        self.args.action, self.args.buttons, self.args.ms, self.args.sticks = "pad", ["cross"], 120, [128]*4
        with patch.object(self.console, "status", return_value=self.sample(12)), patch.object(self.console, "send") as send:
            with self.assertRaises(lab.LabError):
                self.console.control(self.build)
            send.assert_not_called()
            self.args.run_id = "test"
            self.console.control(self.build)
            send.assert_called_once_with("pad", "16384 128 128 128 128 120")

    def test_card_must_roundtrip_before_launch(self):
        image = b"Sony PS2 Memory Card Format ".ljust(8 * 2048 * 528, b"\xff")
        self.args.card = self.root / "seed.ps2"
        self.args.card.write_bytes(image)
        with patch.object(lab, "ftp") as ftp, patch.object(self.console, "send") as send:
            client = ftp.return_value.__enter__.return_value
            client.nlst.return_value = ["Mcd001.ps2"]
            client.retrbinary.side_effect = lambda name, receive, **kwargs: receive(image[:-1] + b"x")
            with self.assertRaisesRegex(lab.LabError, "readback mismatch"):
                self.console.send_launch({"id": "game"}, {})
            send.assert_not_called()
            self.assertEqual(client.storbinary.call_args.args[0], "STOR test.ps2")
            client.nlst.return_value = ["test.ps2"]
            with self.assertRaisesRegex(lab.LabError, "already exists"):
                self.console.send_launch({"id": "game"}, {})
            client.storbinary.assert_called_once()
            client.nlst.return_value = []
            client.retrbinary.side_effect = lambda name, receive, **kwargs: receive(image)
            result = {}
            self.console.send_launch({"id": "game"}, result)
            self.assertEqual(result["card_sha256"], hashlib.sha256(image).hexdigest())
            send.assert_called_once_with("launch-card", "game")

    def test_package(self):
        path = self.root / "lab.pkg"
        data = bytearray(1024**2)
        data[:4] = b"\x7fCNT"
        data[64:100] = lab.CONTENT.encode()
        data[0x430:0x438] = len(data).to_bytes(8, "big")
        meta = dict(build=self.build, sha256=hashlib.sha256(data).hexdigest(), version="00.08")
        Path(str(path) + ".lab.json").write_text(json.dumps(meta))
        path.write_bytes(data)
        self.assertEqual(lab.package(path)[0], meta)
        data[-1] = 1
        path.write_bytes(data)
        with self.assertRaises(lab.LabError):
            lab.package(path)
        data[70] = 0
        meta["sha256"] = hashlib.sha256(data).hexdigest()
        Path(str(path) + ".lab.json").write_text(json.dumps(meta))
        path.write_bytes(data)
        with self.assertRaises(lab.LabError):
            lab.package(path)

    def test_lodestar_install_and_update(self):
        data = b"test"
        meta = dict(build=self.build, sha256=hashlib.sha256(data).hexdigest(), version="00.08")
        info = dict(title_id=lab.TITLE, content_id=lab.CONTENT, title="Caliza Lab", kind="game",
                    app_ver=meta["version"], pkg_size=len(data), install=False, ok=False)
        for previous in [None, "old", meta["sha256"]]:
            info["title"] = "Caliza" if previous else "Caliza Lab"
            with self.subTest(previous=previous), patch.object(lab, "pair"), \
                    patch.object(lab, "request", side_effect=[info, {"ok": True}]) as http, \
                    patch.object(lab, "installed", side_effect=[previous, meta["sha256"]]), \
                    patch.object(self.console, "status", side_effect=ConnectionRefusedError), \
                    patch.object(lab.time, "sleep", self.advance):
                self.console.deploy(meta, data)
                if previous == meta["sha256"]:
                    self.assertEqual(http.call_count, 1)
                else:
                    self.assertIn("install=1", http.call_args.args[2])
                    self.assertEqual(http.call_args.args[4], data)
        name = "Caliza-" + meta["sha256"][:12] + ".pkg"
        rejection = f"[install] /data/lodestar/install/{name}: refused (0x80990088, task -1)"
        for response, message in [
            ({"log": rejection + f"\n[install] /{name}: copy kept for installer retry 1"}, "already installed"),
            ({"log": rejection.replace(name, "other.pkg")}, "Check PS4 notifications"),
            ({"log": rejection + f"\n[install] /{name}: started"}, "Check PS4 notifications"),
            (OSError(), "Check PS4 notifications"),
        ]:
            with self.subTest(message=message), patch.object(lab, "pair"), \
                    patch.object(lab, "request", side_effect=[info, {"ok": True}, response]), \
                    patch.object(lab, "installed", return_value="old"), patch.object(lab.time, "sleep", self.advance), \
                    patch.object(self.console, "status", side_effect=ConnectionRefusedError), \
                    patch.object(lab.time, "monotonic", lambda: self.clock), self.assertRaisesRegex(lab.LabError, message):
                self.console.deploy(meta, data)


if __name__ == "__main__":
    unittest.main()
