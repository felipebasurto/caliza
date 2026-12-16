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
                                    duration=1, boot_timeout=10, crc=None, capture=0, install_timeout=10)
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
        with patch.object(lab, "pair"), patch.object(lab, "request", side_effect=[info, {"ok": True}]), \
                patch.object(lab, "installed", return_value="old"), patch.object(lab.time, "sleep", self.advance), \
                patch.object(self.console, "status", side_effect=ConnectionRefusedError), \
                patch.object(lab.time, "monotonic", lambda: self.clock), self.assertRaisesRegex(lab.LabError, "unconfirmed"):
            self.console.deploy(meta, data)


if __name__ == "__main__":
    unittest.main()
