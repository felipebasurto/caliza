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


EE_CYCLES = 294912000


def boot_line(t, eecy, state=2):
    return (f"[boot] t+{t}s state={state} eepc=00081fc0 eecy={eecy} "
            f"ioppc=0000be9c iopcy=1 rec=1/1\n")


def threads_line(gs_idle, waitgs, vsyncq=None):
    # ee_vsyncq_ms sits between the old fields on purpose: parsers must keep
    # matching logs that omit it and logs that insert it mid-line.
    line = (f"[threads] draws=0 gs_idle_ms={gs_idle} ee_waitgs_ms={waitgs}(0) ")
    if vsyncq is not None:
        line += f"ee_vsyncq_ms={vsyncq} "
    line += "ee_ringfull_ms=0(0) ee_waitvu_ms=0 ee_vuring_ms=0 ticker_cpu=2\n"
    return line


def verdict_of(out):
    mark = "== VEREDICTO RAPIDO =="
    idx = out.find(mark)
    return out[idx:] if idx >= 0 else out


class AnalyzeRunUnitsTest(AnalyzeRunPauseTest):
    def test_wall_time_uses_speed_not_a_fake_second(self):
        # 50 vsyncs at 64% take 1.56 s of wall. 1430 GPU ms in that window is
        # ~915 ms/s (92% busy), not 143% of a 1000 ms wall second.
        base = 1000000000
        delta = EE_CYCLES * 64 // 100
        boot = (
            boot_line(10, base)
            + boot_line(11, base + delta)
            + "[pgs] last 50 vsyncs: shown=50 (with game image 50) skipped_dup=0 "
              "begin_frame_failed=0 render_passes=50 | total shown 50\n"
            + "[pgs-ts] gpu ms: shading=1420.0 binning=0.0 tri=0.0 upload=0.0 "
              "copy=0.0 sync=0.0 palette=0.0 readback=0.0 vsync=0.0 heur=7.5 clear=2.5\n"
        )
        out = self.run_analyzer(boot)
        self.assertIn(
            "1430 ms/50 vsyncs | 915 ms/s pared (92% GPU ocupada, 1.56 s de pared por 50 vsyncs)",
            out)
        self.assertNotIn("143%", out)
        self.assertNotIn("1430 ms/s", out)
        self.assertNotIn("de cada ~1000", out)
        heur = next(line for line in out.splitlines() if line.strip().startswith("heur:"))
        clear = next(line for line in out.splitlines() if line.strip().startswith("clear:"))
        self.assertIn("media=7.5", heur)
        self.assertIn("media=2.5", clear)
        self.assertIn("ms/50 vsyncs", heur)

    def test_old_log_without_new_fields_still_parses(self):
        base = 1000000000
        boot = (
            boot_line(1, base)
            + boot_line(2, base + EE_CYCLES)
            + threads_line(400, 1)
            + "[pgs] last 50 vsyncs: shown=50 (with game image 50) skipped_dup=0 "
              "begin_frame_failed=0 render_passes=50 | total shown 50\n"
            + "[pgs-ts] gpu ms: shading=100.0 binning=0.0 tri=0.0 upload=0.0 "
              "copy=0.0 sync=0.0 palette=0.0 readback=0.0 vsync=0.0\n"
        )
        out = self.run_analyzer(boot)
        self.assertNotIn("== PGS DIAG ==", out)
        self.assertFalse(any(line.strip().startswith("ee_vsyncq:") for line in out.splitlines()))
        self.assertFalse(any(line.strip().startswith("heur:") for line in out.splitlines()))
        waitgs = next(line for line in out.splitlines() if line.strip().startswith("ee_waitgs:"))
        self.assertIn("media=1.0", waitgs)
        self.assertIn(
            "100 ms/50 vsyncs | 100 ms/s pared (10% GPU ocupada, 1.00 s de pared por 50 vsyncs)",
            out)
        self.assertIn("velocidad completa", verdict_of(out))

    def test_low_speed_with_idle_gs_is_still_ee_bound(self):
        base = 1000000000
        boot = (
            boot_line(1, base)
            + boot_line(2, base + EE_CYCLES * 80 // 100)
            + threads_line(400, 0)
        )
        out = self.run_analyzer(boot)
        self.assertIn("EE sin esperas = cuello EE", verdict_of(out))

    def test_saturated_gs_is_not_ee_bound_without_vsyncq_field(self):
        # Old logs have no ee_vsyncq_ms. A median gs_idle under 50 ms still
        # means the GS is full, even when the mean is pulled up by one spike
        # and ee_waitgs stays at 0.
        base = 1000000000
        boot = (
            boot_line(1, base)
            + boot_line(2, base + EE_CYCLES * 80 // 100)
            + threads_line(10, 0)
            + threads_line(40, 0)
            + threads_line(200, 0)
        )
        out = self.run_analyzer(boot)
        self.assertNotIn("EE sin esperas", verdict_of(out))
        self.assertIn("GS saturado", verdict_of(out))
        self.assertNotIn("ee_vsyncq_ms", verdict_of(out))
        # Mean is (10+40+200)/3 = 83.3. Only the median is under 50, so the
        # verdict must not claim both statistics crossed the line.
        text = verdict_of(out)
        self.assertIn("gs_idle mediana 40.0 ms < 50", text)
        self.assertNotIn("media/mediana", text)
        self.assertNotIn("gs_idle media ", text)

    def test_ee_vsyncq_with_idle_gs_is_not_ee_bound(self):
        base = 1000000000
        boot = (
            boot_line(1, base)
            + boot_line(2, base + EE_CYCLES * 70 // 100)
            + threads_line(400, 0, vsyncq=20)
            + threads_line(380, 1, vsyncq=10)
        )
        out = self.run_analyzer(boot)
        text = verdict_of(out)
        self.assertNotIn("EE sin esperas", text)
        self.assertNotIn("GS saturado", text)
        self.assertIn("ee_vsyncq_ms", text)
        self.assertIn("vsyncq", text)
        vsyncq = next(line for line in out.splitlines() if line.strip().startswith("ee_vsyncq:"))
        self.assertIn("media=15.0", vsyncq)
        ring = next(line for line in out.splitlines() if line.strip().startswith("ringfull:"))
        self.assertIn("media=0.0", ring)

    def test_full_speed_idle_does_not_hide_saturated_slow_seconds(self):
        # Session median gs_idle is high because the easy seconds are idle.
        # The slow second has gs_idle 0 and ee_waitgs 0: that is a full GS,
        # not an EE bottleneck.
        base = 1000000000
        boot = (
            boot_line(1, base)
            + threads_line(400, 0)
            + boot_line(2, base + EE_CYCLES)
            + threads_line(0, 0)
            + boot_line(3, base + EE_CYCLES + EE_CYCLES * 64 // 100)
        )
        out = self.run_analyzer(boot)
        text = verdict_of(out)
        self.assertNotIn("EE sin esperas", text)
        self.assertIn("GS saturado", text)
        self.assertIn("en segundos exigentes", out)

    def test_pgs_diag_parses_and_skips_pause_and_old_logs_omit_it(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[pgs-diag] submits=10 fence_wait_ms=4.0 ss_disp=8 1x_disp=40 alias=3 step=1 reasons=alias,clear
[pause] opened (trigger: test)
[pgs-diag] submits=999 fence_wait_ms=999 ss_disp=999 1x_disp=999 alias=999 step=999 reasons=paused
[pause] vm resumed
[pgs-diag] submits=20 fence_wait_ms=6.0 ss_disp=10 1x_disp=44 alias=1 step=2 reasons=step
"""
        out = self.run_analyzer(boot)
        self.assertIn("== PGS DIAG ==", out)
        self.assertIn("muestras: 2", out)
        self.assertIn("lineas pgs-diag excluidas por pausa: 1", out)
        submits = next(line for line in out.splitlines() if line.strip().startswith("submits:"))
        self.assertIn("media=15.0", submits)
        one_x = next(line for line in out.splitlines() if line.strip().startswith("1x_disp:"))
        self.assertIn("media=42.0", one_x)
        self.assertFalse(any(line.strip().startswith("x_disp:") for line in out.splitlines()))
        self.assertIn("reasons: alias x1, clear x1, step x1", out)
        self.assertNotIn("paused", out)
        self.assertNotIn("999", out)

    def test_state_load_jump_is_not_speed_and_does_not_scale_gpu(self):
        # Restoring a savestate jumps eecy by ~100 emulated seconds. That
        # interval is not 10000% speed, and it must not be the divisor for
        # the GPU window printed in the previous second.
        base = 1000000000
        boot = (
            boot_line(10, base)
            + boot_line(11, base + EE_CYCLES * 64 // 100)
            + "[pgs] last 50 vsyncs: shown=50 (with game image 50) skipped_dup=0 "
              "begin_frame_failed=0 render_passes=50 | total shown 50\n"
            + "[pgs-ts] gpu ms: shading=1430.0 binning=0.0 tri=0.0 upload=0.0 "
              "copy=0.0 sync=0.0 palette=0.0 readback=0.0 vsync=0.0\n"
            + "[state] loaded /tmp/slot.p2s: 14 entries\n"
            + boot_line(12, base + EE_CYCLES * 64 // 100 + EE_CYCLES * 100)
        )
        out = self.run_analyzer(boot)
        self.assertIn("saltos de eecy descartados", out)
        self.assertIn("media global 64.0%", out)
        self.assertNotIn("10000", out)
        self.assertIn(
            "1430 ms/50 vsyncs | 915 ms/s pared (92% GPU ocupada, 1.56 s de pared por 50 vsyncs)",
            out)

    def test_paused_vm_state_is_not_a_playing_second(self):
        base = 1000000000
        boot = (
            boot_line(1, base)
            + boot_line(2, base + EE_CYCLES)
            + boot_line(3, base + EE_CYCLES + EE_CYCLES // 10, state=3)
            + boot_line(4, base + EE_CYCLES + EE_CYCLES // 10 + EE_CYCLES * 80 // 100)
        )
        out = self.run_analyzer(boot)
        self.assertIn("segundos con la VM en pausa (state!=2): 1", out)
        self.assertIn("peor segundo jugando: t+4s a 80%", out)
        self.assertNotIn("t+3s", out)
        self.assertIn("media global 90.0%", out)

    def test_pgs_diag_reason_counts_are_summed(self):
        # Matches the renderer line: reasons=sub:N,tex:N,copy:N,ovf:N,fbp:N,host:N,pres:N
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[pgs-diag] submits=10 fence_wait_ms=1.5 ss_disp=4 1x_disp=20 alias=1 step=2 reasons=sub:4,tex:2,copy:0,ovf:1,fbp:0,host:0,pres:1
[pgs-diag] submits=12 fence_wait_ms=2.5 ss_disp=5 1x_disp=22 alias=0 step=1 reasons=sub:1,tex:0,copy:0,ovf:0,fbp:0,host:3,pres:0
"""
        out = self.run_analyzer(boot)
        self.assertIn("reasons: sub x5, host x3, tex x2, ovf x1, pres x1", out)
        self.assertNotIn("copy x", out)
        self.assertNotIn("fbp x", out)


if __name__ == "__main__":
    unittest.main()
