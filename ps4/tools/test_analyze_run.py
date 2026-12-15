#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Caliza contributors
# SPDX-License-Identifier: GPL-3.0+

import importlib.util
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ANALYZE = os.path.join(ROOT, "ps4", "tools", "analyze_run.py")
SPEC = importlib.util.spec_from_file_location("analyze_run", ANALYZE)
analyze_mod = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(analyze_mod)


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

    def test_cdvd_pending_vs_idle_and_recovery(self):
        wait = ("[cdvd] sectors=0 retries=0 failures=0 past_end=0 last_failure_lsn=0 "
                "dma_waits=1 waiting_dma=1 reading=0 lsn=42 remaining=5 limit=100 cmd=08 ready=80 irq=00\n")
        idle = wait.replace("waiting_dma=1", "waiting_dma=0").replace("remaining=5", "remaining=0")
        progress = idle.replace("sectors=0", "sectors=5")
        self.assertIn("esperando DMA en el sector 42 durante 2 muestras", self.run_analyzer(progress + wait * 2))
        for log in (idle * 3, wait, wait + wait.replace("lsn=42", "lsn=43"),
                    wait * 2 + progress, wait + wait.replace("remaining=5", "remaining=0")):
            self.assertNotIn("esperando DMA", self.run_analyzer(log))
        self.assertNotIn("== CDVD ==", self.run_analyzer("[cdvd] sectors=0 retries=0\n"))

    def test_cdvd_retries_vs_failures(self):
        sample = ("[cdvd] sectors=8 retries=2 failures=0 past_end=0 last_failure_lsn=0 "
                  "dma_waits=0 waiting_dma=0 reading=0 lsn=17 remaining=0 limit=100\n")
        self.assertNotIn("agotó", self.run_analyzer(sample))
        past = sample.replace("past_end=0", "past_end=1").replace("last_failure_lsn=0", "last_failure_lsn=100")
        self.assertNotIn("agotó", self.run_analyzer(past))
        out = self.run_analyzer(sample.replace("failures=0", "failures=1") + past)
        self.assertIn("sectores transferidos=16 reintentos=4 fallos=1 fuera de rango=1", out)
        self.assertIn("último sector con error=100 límite=100", out)
        self.assertIn("agotó los reintentos", out)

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

    def test_isolated_vsyncq_spikes_do_not_hide_idle_gs(self):
        boot = boot_line(1, EE_CYCLES) + boot_line(2, EE_CYCLES * 3 // 2)
        boot += threads_line(920, 0, vsyncq=0) * 20 + threads_line(100, 0, vsyncq=458)
        out = self.run_analyzer(boot)
        self.assertIn("picos de vsyncq", out)
        self.assertIn("EE sin esperas = cuello EE", verdict_of(out))
        self.assertNotIn("9. cuello probable: GS/GPU", out)

    def test_packed_unpack_uses_deltas_and_ignores_counter_reset(self):
        boot = (
            "[mtvu] ringstalls=60 packed_upk=100/100\n"
            "[mtvu] ringstalls=40 packed_upk=24676/32868\n"
            "[mtvu] ringstalls=50 packed_upk=0/0\n"
        )
        out = self.run_analyzer(boot)
        self.assertIn("MTVU ringstalls/s: media=50.0", out)
        self.assertIn("VIF1 UNPACK directo: 24576/32768 (75.0%), 1.00 MiB", out)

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

    def test_pgs_diag_extended_fields_and_pcause_are_parsed(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[pgs-diag] submits=10 fence_wait_ms=1.5 ss_disp=4 1x_disp=20 simplefam_disp=7 fastmsaa_disp=3 qclear_disp=2 compile_fail=0 submit_fail=1 alias=1 step=2 reasons=sub:4,tex:0,copy:0,ovf:0,fbp:0,host:0,pres:1 pcause=prims:0,rp:1,img:2,scratch:0,copies:1,pal:0 black=shown0:0,noimg:0,int0:0,begin:0,present:0,consec:0
"""
        out = self.run_analyzer(boot)
        self.assertIn("simplefam_disp:", out)
        self.assertIn("fastmsaa_disp:", out)
        self.assertIn("qclear_disp:", out)
        self.assertIn("compile_fail:", out)
        self.assertIn("submit_fail:", out)
        self.assertIn("pc_prims:", out)
        self.assertIn("pc_img:", out)
        self.assertIn("6. PGS shading: simplefam 7.0/ventana, fastmsaa 3.0/ventana, qclear 2.0/ventana", out)
        self.assertIn("7. pressure causes: rp 1.0, img 2.0, copies 1.0", out)

    def test_pgs_diag_old_pressure_name_and_missing_new_fields_stay_compatible(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[pgs-diag] submits=10 fence_wait_ms=1.5 ss_disp=4 1x_disp=20 simple_disp=2 alias=1 step=2 reasons=sub:4,tex:0,copy:0,ovf:0,fbp:0,host:0,pres:1 pres_causes=prim:1,rp:0,img:0,scr:1,copy:0,pal:0
"""
        out = self.run_analyzer(boot)
        self.assertIn("pc_prims:", out)
        self.assertIn("pc_scratch:", out)
        self.assertIn("6. PGS shading: simplefam 2.0/ventana", out)
        self.assertIn("7. pressure causes: prim 1.0, scratch 1.0", out)

    def test_blackguard_lines_are_reported_without_being_errors(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[pgs-black] ALERT consecutive_bad_vsyncs=150 shown0=120 noimg=27 int0=0 begin=2 present=1 compile_fail_win50=0 submit_fail_win50=0 render_passes=42
[pgs-black] recovered after 151 bad vsyncs internal=640x448 render_passes=42
"""
        out = self.run_analyzer(boot)
        self.assertIn("== PGS BLACK GUARD (2) ==", out)
        self.assertIn("8. black guard: ALERTA (1 eventos)", out)
        self.assertIn("== ERRORES (0) ==", out)

    def test_extended_threads_and_mtvu_feed_summary(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[threads] gs_idle_ms=700.0 ee_waitgs_ms=10.0 ee_ringfull_ms=0.0 ee_waitvu_ms=20.0 ee_vuring_ms=30.0 ee_vsyncq_ms=5.0 ee_throttle_ms=40.0 ee_busy_ms=930.0 gpu_busy_ms=610.0
[mtvu] per s: kicks=10 coalesced=1 ringstalls=0 laps ee/vu=1/1 wakeups=1 spin/sleep=0/0 | backlog hwm 1 KB (cap 512 KB) vuring=30ms waitvu=20ms vu_busy=345ms vu_exec_credit=0ms vu_wait_spin/sleep=0/0ms ee_spin/yield=0/0 mpg_rate=3/4 mpg_total=7/10
[mtvu] per s: kicks=10 coalesced=1 ringstalls=0 laps ee/vu=1/1 wakeups=1 spin/sleep=0/0 | backlog hwm 1 KB (cap 512 KB) vuring=30ms waitvu=20ms vu_busy=355ms vu_exec_credit=0ms vu_wait_spin/sleep=0/0ms ee_spin/yield=0/0 mpg_rate=4/6 mpg_total=14/20
"""
        out = self.run_analyzer(boot)
        self.assertIn("== MTVU/VU ==", out)
        self.assertIn("mpg hit rate sesion: 70.0%", out)
        self.assertIn("2. EE CPU: 930/930 ms/s", out)
        self.assertIn("3. VU: busy 350/355 ms/s mpg 70%", out)
        self.assertIn("5. GPU: busy 610/610 ms/s real", out)

    def test_extended_threads_gpu_unknown_and_no_pgsts_is_explicit(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[threads] gs_idle_ms=700.0 ee_waitgs_ms=10.0 ee_ringfull_ms=0.0 ee_waitvu_ms=20.0 ee_vuring_ms=30.0 ee_vsyncq_ms=5.0 ee_throttle_ms=40.0 ee_busy_ms=930.0 gpu_busy_ms=-1 gpu_worksum_ms=-1 gpu_window_ms=1000 gpu_overlap=0
"""
        out = self.run_analyzer(boot)
        self.assertIn("5. GPU: sin medicion real; gpu_busy_ms ausente/desconocido y pgsts off", out)

    def test_parse_diag_black_nested_fields_direct(self):
        line = ("[pgs-diag] submits=1 fence_wait_ms=0.5 ss_disp=1 1x_disp=2 "
                "simple_disp=3 fastmsaa_disp=0 qclear_disp=0 alias=0 step=0 "
                "reasons=sub:1,tex:0,copy:0,ovf:0,fbp:0,host:0,pres:0 "
                "pcause=prims:0,rp:0,img:0,scratch:0,copies:0,pal:0 "
                "black=shown0:4,noimg:3,int0:1,begin:2,present:1,consec:37")
        parsed = analyze_mod.parse_diag(line)
        self.assertIsNotNone(parsed)
        fields, reasons = parsed
        self.assertEqual(fields["black_shown0"], 4.0)
        self.assertEqual(fields["black_noimg"], 3.0)
        self.assertEqual(fields["black_int0"], 1.0)
        self.assertEqual(fields["black_begin"], 2.0)
        self.assertEqual(fields["black_present"], 1.0)
        self.assertEqual(fields["black_consec"], 37.0)
        self.assertEqual(fields["simplefam_disp"], 3.0)
        self.assertNotIn("simple_disp", fields)
        self.assertEqual(reasons, "sub:1,tex:0,copy:0,ovf:0,fbp:0,host:0,pres:0")

    def test_black_diag_subthreshold_causes_feed_summary(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[pgs-diag] submits=10 fence_wait_ms=1.0 ss_disp=4 1x_disp=20 simplefam_disp=2 fastmsaa_disp=0 qclear_disp=0 compile_fail=0 submit_fail=0 alias=0 step=0 reasons=sub:1,tex:0,copy:0,ovf:0,fbp:0,host:0,pres:0 pcause=prims:0,rp:0,img:0,scratch:0,copies:0,pal:0 black=shown0:2,noimg:2,int0:0,begin:1,present:0,consec:20
[pgs-diag] submits=10 fence_wait_ms=1.0 ss_disp=4 1x_disp=20 simplefam_disp=2 fastmsaa_disp=0 qclear_disp=0 compile_fail=0 submit_fail=0 alias=0 step=0 reasons=sub:1,tex:0,copy:0,ovf:0,fbp:0,host:0,pres:0 pcause=prims:0,rp:0,img:0,scratch:0,copies:0,pal:0 black=shown0:3,noimg:1,int0:2,begin:0,present:1,consec:37
"""
        out = self.run_analyzer(boot)
        self.assertIn("black_shown0:", out)
        self.assertIn("black_consec:", out)
        self.assertIn(
            "8. black guard: sin alertas; diag racha max 37/150, causas shown0 5, noimg 3, int0 2, begin 1, present 1",
            out)

    def test_eefast_vu1_mpg_current_format_is_parsed(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[eefast] per s: vif1 passes in place=0 FlushCache HLE=0 | GetThreadId cached=0 checked=0 mismatched=0 (total 0) | dvif compile=0 hit=0 fallback=0 | cop0 skip/forced: ERET=0/0 EI=0/0 status=0/0 tmr=0 (kept intc=0 dmac=0 tmr=0 vu0=0) | vif1 fast=0 slow=0 whole_upk=0 | vu1 mpg same=10/20 | wider wait loops: fast-forwards=0 blocks=0 (total)
[eefast] per s: vif1 passes in place=0 FlushCache HLE=0 | GetThreadId cached=0 checked=0 mismatched=0 (total 0) | dvif compile=0 hit=0 fallback=0 | cop0 skip/forced: ERET=0/0 EI=0/0 status=0/0 tmr=0 (kept intc=0 dmac=0 tmr=0 vu0=0) | vif1 fast=0 slow=0 whole_upk=0 | vu1 mpg same=25/40 | wider wait loops: fast-forwards=0 blocks=0 (total)
"""
        out = self.run_analyzer(boot)
        self.assertIn("== MTVU/VU ==", out)
        self.assertIn("mpg hit rate sesion: 75.0% (15/20)", out)

    def test_threads_gpu_wall_overlap_fields_are_parsed(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[threads] gs_idle_ms=700.0 ee_waitgs_ms=10.0 ee_ringfull_ms=0.0 ee_waitvu_ms=20.0 ee_vuring_ms=30.0 ee_vsyncq_ms=5.0 ee_throttle_ms=40.0 ee_busy_ms=930.0 gpu_busy_ms=1000.0 gpu_worksum_ms=1250.0 gpu_window_ms=1100.0 gpu_overlap=1 ticker_cpu=2
"""
        out = self.run_analyzer(boot)
        self.assertIn("gpu_window: media=1100.0", out)
        self.assertIn("gpu_worksum: media=1250.0", out)
        self.assertIn("5. GPU: busy 1000/1000 ms/s real (suma etapas 1250/1250 ms/s, overlap 1/1, busy clampado)", out)

    def test_legacy_ee_busy_approximation_includes_all_waits_and_throttle(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=294912000 ioppc=0000be9c iopcy=1 rec=1/1
[threads] gs_idle_ms=700.0 ee_waitgs_ms=100.0 ee_ringfull_ms=50.0 ee_waitvu_ms=25.0 ee_vuring_ms=25.0 ee_vsyncq_ms=100.0 ee_throttle_ms=200.0 ticker_cpu=2
"""
        out = self.run_analyzer(boot)
        self.assertIn("2. EE CPU: 500/500 ms/s aprox", out)

    def test_vu1_saturated_with_unloaded_gpu_and_zero_vsyncq_is_not_blamed_on_gpu(self):
        boot = """[boot] t+1s state=2 eepc=00081fc0 eecy=100000000 ioppc=0000be9c iopcy=1 rec=1/1
[boot] t+2s state=2 eepc=00081fc0 eecy=218000000 ioppc=0000be9c iopcy=1 rec=1/1
[threads] draws=0 gs_idle_ms=0 ee_waitgs_ms=0(0) ee_ringfull_ms=0(0) ee_waitvu_ms=0 ee_vuring_ms=110 ee_vsyncq_ms=0 ee_throttle_ms=0 ee_busy_ms=990 gpu_busy_ms=400 gpu_worksum_ms=400 gpu_window_ms=1003 gpu_overlap=0 ticker_cpu=2
[mtvu] per s: kicks=80000 coalesced=70000 ringstalls=4500 laps ee/vu=35/35 wakeups=50 spin/sleep=50/0 | backlog hwm 2047 KB (cap 2048 KB) vuring=110ms waitvu=0ms vu_busy=995ms vu_exec_credit=900ms vu_wait_spin/sleep=5/0ms ee_spin/yield=50000/9000 mpg_rate=500/1500 mpg_total=1000/3000
"""
        out = self.run_analyzer(boot)
        self.assertIn("9. cuello probable: VU1/MTVU (+ EE), GS sin backpressure pero cerca del limite", out)
        self.assertIn("El cuello principal es VU1/MTVU + EE, no GPU.", out)


if __name__ == "__main__":
    unittest.main()
