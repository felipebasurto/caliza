#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Caliza contributors
# SPDX-License-Identifier: GPL-3.0+

import os
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ANALYZE = os.path.join(ROOT, "ps4", "tools", "analyze_run.py")


class AnalyzeRunPauseTest(unittest.TestCase):
    def run_analyzer(self, boot):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "boot.log"), "w") as f:
                f.write(boot)
            proc = subprocess.run(
                [sys.executable, ANALYZE, d], text=True,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(proc.returncode, 0, proc.stdout)
        return proc.stdout

    def test_pause_and_first_resume_window_are_excluded(self):
        # t+1/t+2 give one non-zero speed sample. The first GPU window is combat.
        # The pause itself has no vsync window; the first window after resume crosses
        # the pause/menu transition and must not enter the pgsts statistics.
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[threads] draws=0 gs_idle_ms=100 ee_waitgs_ms=0(0) ee_ringfull_ms=0(0) ee_waitvu_ms=0 ee_vuring_ms=0 ticker_cpu=2
[pgs] last 50 vsyncs: shown=50 (with game image 50) skipped_dup=0 begin_frame_failed=0 render_passes=50 | total shown 50
[pgs-ts] gpu ms: shading=100.0 binning=0.0 tri=0.0 upload=0.0 copy=0.0 sync=0.0 palette=0.0 readback=0.0 vsync=0.0
[boot] t+2s state=2 eepc=00081fc0 eecy=589824000 ioppc=0000be9c iopcy=2 rec=1/1
[pause] opened (trigger: test)
[pause] vm paused
[threads] draws=0 gs_idle_ms=10 ee_waitgs_ms=900(1) ee_ringfull_ms=0(0) ee_waitvu_ms=0 ee_vuring_ms=0 ticker_cpu=2
[pause] closed (reason: circle)
[pause] vm resumed
[threads] draws=0 gs_idle_ms=20 ee_waitgs_ms=500(1) ee_ringfull_ms=0(0) ee_waitvu_ms=0 ee_vuring_ms=0 ticker_cpu=2
[pgs] last 50 vsyncs: shown=50 (with game image 50) skipped_dup=0 begin_frame_failed=0 render_passes=50 | total shown 100
[pgs-ts] gpu ms: shading=900.0 binning=0.0 tri=0.0 upload=0.0 copy=0.0 sync=0.0 palette=0.0 readback=0.0 vsync=0.0
[threads] draws=0 gs_idle_ms=120 ee_waitgs_ms=0(0) ee_ringfull_ms=0(0) ee_waitvu_ms=0 ee_vuring_ms=0 ticker_cpu=2
[pgs] last 50 vsyncs: shown=50 (with game image 50) skipped_dup=0 begin_frame_failed=0 render_passes=50 | total shown 150
[pgs-ts] gpu ms: shading=200.0 binning=0.0 tri=0.0 upload=0.0 copy=0.0 sync=0.0 palette=0.0 readback=0.0 vsync=0.0
"""
        out = self.run_analyzer(boot)
        self.assertIn("ventanas PGS excluidas por pausa/transicion: 1", out)
        self.assertIn("ventanas pgsts excluidas por pausa/transicion: 1", out)
        self.assertIn("muestras de hilos excluidas por pausa/transicion: 2", out)
        shading = next(line for line in out.splitlines() if line.strip().startswith("shading:"))
        self.assertIn("media=150.0", shading)
        self.assertIn("max=200.0", shading)
        self.assertNotIn("max=900.0", shading)
        waitgs = next(line for line in out.splitlines() if line.strip().startswith("ee_waitgs:"))
        self.assertIn("max=0.0", waitgs)

    def test_unpaused_logs_keep_all_windows(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[pgs] last 50 vsyncs: shown=50 (with game image 50) skipped_dup=0 begin_frame_failed=0 render_passes=50 | total shown 50
[pgs-ts] gpu ms: shading=100.0 binning=0.0 tri=0.0 upload=0.0 copy=0.0 sync=0.0 palette=0.0 readback=0.0 vsync=0.0
"""
        out = self.run_analyzer(boot)
        self.assertNotIn("excluidas por pausa/transicion", out)
        self.assertIn("ventanas con datos: 1", out)


if __name__ == "__main__":
    unittest.main()
