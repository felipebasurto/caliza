# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import caliza_agent as agent


class AgentTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.build = "caliza-" + "f"*40
        self.serials = ["SLPM-65324", "SCPS-15001"]

    def test_code_and_port(self):
        probe = dict(build=self.build, mode="menu", session="abc")
        with patch.object(agent, "PINNED_BUILD", self.build), patch.object(Path, "home", return_value=self.root), \
                patch.object(agent.lab, "request", side_effect=[probe, {"paired":False}, {"paired":True}]) as http, \
                patch.object(agent.time, "sleep"), patch.object(agent.secrets, "randbelow", return_value=123), \
                patch.object(agent.lab.Console, "catalog", return_value=[]), contextlib.redirect_stderr(io.StringIO()) as err:
            agent.main(["list", "http://192.168.1.15:8849/"])
            self.assertIn("000123", err.getvalue())
            first, second = http.call_args_list[1:]
            self.assertEqual(first, second)
            self.assertEqual(first.args[:3], ("192.168.1.15", 8849, "/api/control/pair"))
            self.assertEqual(first.args[3]["X-Caliza-Session"], "abc")
            key = first.args[3]["X-Caliza-Key"]
            self.assertRegex(key, "^[0-9a-f]{64}$")
            self.assertNotIn(key, err.getvalue())
            self.assertEqual(first.args[4], b"000123")

    def test_wrong_build_and_denied(self):
        for probe, count in [({"build":"old"}, 1), (dict(build=self.build, mode="menu", session="xyz"), 2)]:
            with patch.object(agent, "PINNED_BUILD", self.build), patch.object(Path, "home", return_value=self.root), \
                    patch.object(agent.lab, "request", side_effect=[probe, agent.lab.Refused("pair", 403, "")]) as http, \
                    patch.object(agent.lab.Console, "catalog") as catalog, self.assertRaises(ValueError):
                try:
                    agent.main(["list", "192.168.1.15"])
                finally:
                    self.assertEqual(http.call_count, count)
                    catalog.assert_not_called()

    def test_reject_foreign_addresses(self):
        for url in ("http://8.8.8.8", "192.168.1.2:8888", "192.168.1.2/api", "http://user@192.168.1.2"):
            with self.assertRaises(agent.argparse.ArgumentTypeError):
                agent.endpoint(url)

    def test_control_uses_run_and_build(self):
        with patch.object(agent, "PINNED_BUILD", self.build), patch.object(agent, "connect"), \
                patch.object(agent.lab.Console, "status", return_value=dict(owned=True, run="b"*64,
                    session="one", vm_running=True, mode="game", elf_crc="12345678")) as status, \
                patch.object(agent.lab.Console, "send") as send:
            agent.main(["pad", "192.168.1.15", "--run-id", "b"*64, "--buttons", "start"])
            status.assert_called_once_with(self.build)
            self.assertEqual(send.call_args.args[0], "pad")

    def test_batch_and_review(self):
        games = [dict(serial=s, title="PRIVATE", id="private path") for s in self.serials]
        def run(console, game, build, steps, folder):
            self.assertEqual(self.build, build)
            folder.mkdir()
            result = dict(game=game, build=build, samples=[dict(owned=True, vm_running=True,
                          build=build, pgs=True, run="PRIVATE")], counter_hz=24.75,
                          verdict="boot_progress", library_ready=True)
            agent.lab.save(folder / "result.json", result)
            (folder / "boot.log").write_text(
                "[pgs] super sampling X4 (PRIVATE)\n"
                "[boot] t+1s state=2 PRIVATE\n[scene] ms=1000 vsync=25 csc=8 ee=999 gpu=-1\n"
                "[boot] t+2s state=2 PRIVATE\n[scene] ms=1000 vsync=60 csc=0 ee=500 gpu=700\n"
                "[boot] t+3s state=2 PRIVATE\n[scene] ms=1000 vsync=40 csc=1 ee=990 gpu=-1 PRIVATE\n"
                "[boot] t+4s state=2 PRIVATE\n")
            return result
        with patch.object(agent, "PINNED_BUILD", self.build), patch.object(agent, "connect"), \
                patch.object(agent.lab.Console, "catalog", return_value=games), \
                patch.object(agent.lab.Console, "test", run), patch.object(agent.lab, "package", side_effect=AssertionError):
            self.assertEqual(agent.main(["test", "192.168.1.15", "--all", "--out", str(self.root)]), 0)
        batch, = self.root.glob("batch-*")
        self.assertEqual((batch / "review.md").read_text().strip(), agent.report(batch))
        for serial in self.serials:
            self.assertIn(serial, agent.report(batch))
        text = agent.report(batch, self.serials[0])
        self.assertIn("PGS X4", text)
        self.assertNotIn("PRIVATE", text)
        self.assertNotIn(self.serials[1], text)
        self.assertIn("25.0 over 1.0s · 100%/?", text)
        self.assertIn("60.0 over 1.0s · 50%/70%", text)
        url = "https://github.com/felipebasurto/caliza/issues/20"
        digest = hashlib.sha256((url + "\n" + text).encode()).hexdigest()
        with patch.object(agent.subprocess, "run") as send, patch.object(agent.subprocess, "check_output") as get:
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as err:
                agent.share(text, 20, None)
                self.assertIn(digest, err.getvalue())
            for body, issue in [(text+"x",20), (text,21)]:
                with self.assertRaises(ValueError):
                    agent.share(body, issue, digest)
            get.assert_not_called()
            get.return_value = json.dumps(dict(html_url=url, state="open", pull_request={}))
            with self.assertRaises(ValueError):
                agent.share(text, 20, digest)
            send.assert_not_called()
            get.return_value = json.dumps(dict(html_url=url, state="open"))
            agent.share(text, 20, digest)
            send.assert_called_once()
            self.assertEqual(json.loads(send.call_args.kwargs["input"]), {"body":text})

if __name__ == "__main__":
    unittest.main()
