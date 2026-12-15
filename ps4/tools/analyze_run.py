#!/usr/bin/env python3
"""Analiza los logs de una sesion de consola Caliza y resume la evidencia de rendimiento.

Uso: python3 ps4/tools/analyze_run.py <directorio-de-logs>
Espera boot.log y opcionalmente stderr.log (descargados con upload-manana.sh logs).
Salida: resumen en texto plano pensado para decidir ajustes (SSAA, CPU mode, flags).
"""
import re
import statistics as st
import sys
import os


def read_lines(path):
    if not os.path.exists(path):
        return []
    with open(path, errors="replace") as f:
        return f.read().splitlines()


def pct_stats(values):
    if not values:
        return "sin datos"
    s = sorted(values)
    p90 = s[int(len(s) * 0.9)] if len(s) > 1 else s[0]
    return f"media={st.mean(values):.1f} mediana={st.median(values):.1f} p90={p90:.1f} max={max(values):.1f}"


# One emulated second at 50 Hz is 294912000 EE cycles. [pgs-ts] accumulates GPU ms
# over 50 vsyncs, which is that emulated second on PAL, not one wall second.
EE_CYCLES_PER_SECOND = 294912000.0
# A savestate restores eecy, so one wall second can look like thousands of percent.
# 4x still counts (fast-forward). Above that the counter jumped; it is not a speed.
MAX_BELIEVABLE_SPEED = 400.0
THREAD_RE = re.compile(
    r"gs_idle_ms=([\d.]+).*?ee_waitgs_ms=([\d.]+).*?ee_ringfull_ms=([\d.]+).*?"
    r"ee_waitvu_ms=([\d.]+).*?ee_vuring_ms=([\d.]+)")
VSYNCQ_RE = re.compile(r"ee_vsyncq_ms=([\d.]+)")
EE_BUSY_RE = re.compile(r"ee_busy_ms=([\d.]+)")
EE_THROTTLE_RE = re.compile(r"ee_throttle_ms=([\d.]+)")
GPU_BUSY_RE = re.compile(r"gpu_busy_ms=(-?[\d.]+)")
GPU_WORKSUM_RE = re.compile(r"gpu_worksum_ms=(-?[\d.]+)")
GPU_WINDOW_RE = re.compile(r"gpu_window_ms=(-?[\d.]+)")
GPU_OVERLAP_RE = re.compile(r"gpu_overlap=(-?[\d.]+)")
MTVU_VU_BUSY_RE = re.compile(r"\[mtvu\].*?vu_busy=([\d.]+)ms")
MTVU_STALLS_RE = re.compile(r"\bringstalls=(\d+)")
MTVU_PACKED_RE = re.compile(r"\bpacked_upk=(\d+)/(\d+)")
CDVD_FIELDS = {"sectors", "retries", "failures", "past_end", "last_failure_lsn",
               "waiting_dma", "lsn", "remaining", "limit"}
MPG_TOTAL_RE = re.compile(r"(?:mpg_total|vu1 mpg same)=(\d+)/(\d+)")
PGS_BLACK_RE = re.compile(r"\[pgs-black\]\s*(.*)")
PGS_TS_RE = re.compile(r"\[pgs-ts\] gpu ms: (.+)")
# heur= and clear= are letters/underscores, so this already matches them.
# It must not be used on [pgs-diag]: 1x_disp would be swallowed as x_disp.
PGS_FIELD_RE = re.compile(r"([a-z_]+)=([\d.]+)")
BOOT_T_RE = re.compile(r"\[boot\] t\+(\d+)s")
# state is optional so older lines without it still parse. 2 is running.
EECY_RE = re.compile(r"\[boot\] t\+(\d+)s(?: state=(\d+))?.*?eecy=(\d+)")
DIAG_RE = re.compile(r"\[pgs-diag\]\s*(.*)")
DIAG_NUM_RE = re.compile(r"(?:^|\s)([A-Za-z0-9_]+)=([\d.]+)")
DIAG_ORDER = ("submits", "fence_wait_ms", "ss_disp", "1x_disp", "alias", "step")


def speed_near(speeds, boot_t):
    """Speed of the eecy interval that contains a line stamped at boot_t.

    The sample (t, speed) covers the wall second that ends at t. A [pgs-ts]
    printed just after t+N and before t+(N+1) belongs to the open second, so
    the sample at N+1 wins, then N, then the nearest stamp.
    """
    if boot_t is None or not speeds:
        return None
    by_t = {t: sp for t, sp in speeds}
    for delta in (1, 0, -1):
        sp = by_t.get(boot_t + delta)
        if sp is not None:
            return sp
    return min(speeds, key=lambda s: abs(s[0] - boot_t))[1]


def parse_threads(line):
    m = THREAD_RE.search(line)
    if not m:
        return None
    vals = [float(x) for x in m.groups()]
    vq = VSYNCQ_RE.search(line)
    vals.append(float(vq.group(1)) if vq else None)
    # Optional Ronda 7 fields. Keep positional compatibility with the old five
    # fields plus vsyncq; absent means unknown, never zero. gpu_worksum is the
    # unclamped sum of timestamped GPU stages normalized to the measured wall
    # window; it may overlap, while gpu_busy is its clamped saturation ceiling.
    for regex in (EE_BUSY_RE, EE_THROTTLE_RE, GPU_BUSY_RE,
                  GPU_WORKSUM_RE, GPU_WINDOW_RE, GPU_OVERLAP_RE):
        match = regex.search(line)
        vals.append(float(match.group(1)) if match else None)
    return vals


def _parse_named_counts(text):
    counts = {}
    for part in re.split(r"[,|]", text):
        name, sep, num = part.strip().partition(":")
        if not sep or not name:
            continue
        try:
            counts[name] = float(num)
        except ValueError:
            pass
    return counts


def _extract_nested_field(body, names):
    # reasons/pcause/black are comma-separated nested fields. They have no spaces
    # inside the value, so extract only that token instead of discarding every
    # scalar field that happens to come after them.
    pattern = re.compile(r"(?:^|\s)(?:" + "|".join(names) + r")=([^\s]*)")
    match = pattern.search(body)
    if not match:
        return body, ""
    value = match.group(1).strip()
    body = (body[:match.start()] + " " + body[match.end():]).strip()
    return body, value


def parse_diag(line):
    m = DIAG_RE.search(line)
    if not m:
        return None
    body = m.group(1).strip()
    body, reasons = _extract_nested_field(body, ("reasons",))
    body, pcause = _extract_nested_field(body, ("pcause", "pres_causes"))
    body, black = _extract_nested_field(body, ("black",))
    fields = {name: float(val) for name, val in DIAG_NUM_RE.findall(body)}
    aliases = {
        "prims": "pc_prims", "prim": "pc_prims", "rp": "pc_rp",
        "img": "pc_img", "scratch": "pc_scratch", "scr": "pc_scratch",
        "copies": "pc_copies", "copy": "pc_copies", "pal": "pc_pal",
    }
    for name, val in _parse_named_counts(pcause).items():
        if name in aliases:
            fields[aliases[name]] = val
    for name, val in _parse_named_counts(black).items():
        fields["black_" + name] = val
    # simple_disp was the short-lived Ronda 7 name. The producer counted the
    # whole mutually-exclusive simple family (bits 8/9/11), so expose the honest
    # name even when reading those older lines.
    if "simple_disp" in fields:
        if "simplefam_disp" not in fields:
            fields["simplefam_disp"] = fields["simple_disp"]
        del fields["simple_disp"]
    return fields, reasons


def attach_wall_time(windows, speeds):
    """Seconds of wall per 50-vsync window.

    Prefer the eecy speed: dt_wall = 1 / (speed/100), because 50 vsyncs are one
    emulated second at 50 Hz. Integer [boot] t+Ns stamps quantize a 1.55 s
    window to 1 or 2 and must not be the per-window divisor. They are the
    fallback when that interval has no eecy sample.
    """
    prev_t = None
    for w in windows:
        speed = speed_near(speeds, w["boot_t"])
        from_speed = 100.0 / speed if speed is not None and speed >= 1.0 else None
        measured = None
        if (from_speed is None and prev_t is not None and w["boot_t"] is not None
                and w["boot_t"] > prev_t):
            measured = float(w["boot_t"] - prev_t)
        if from_speed is not None:
            w["dt_wall"] = from_speed
            w["dt_source"] = "eecy"
        elif measured is not None:
            w["dt_wall"] = measured
            w["dt_source"] = "t+"
        else:
            w["dt_wall"] = None
            w["dt_source"] = None
        if w["boot_t"] is not None:
            prev_t = w["boot_t"]


def gs_saturation_note(mean, med):
    """Which gs_idle statistic is under 50 ms. The mean can stay high while the
    median is 0: a few idle seconds must not hide a saturated GS."""
    bits = []
    if med < 50:
        bits.append(f"gs_idle mediana {med:.1f} ms < 50")
    if mean < 50:
        bits.append(f"gs_idle media {mean:.1f} ms < 50")
    return " y ".join(bits) + " (GS saturado)"


def gpu_lectura(busy, normalized, demanding=False):
    if demanding:
        basis = "p90 por segundo de pared"
    elif normalized:
        basis = "por segundo de pared"
    else:
        basis = "por 50 vsyncs (sin normalizar a pared)"
    if busy < 400:
        return f"  lectura: GPU muy holgada ({basis}) -> el SSAA alto probablemente entra; el cuello es CPU"
    if busy < 800:
        return f"  lectura: GPU ocupada a medias ({basis}) -> SSAA 2x posible, 3x justo"
    return f"  lectura: GPU cerca del limite ({basis}) -> subir SSAA costara velocidad"


def mean_p90(values):
    if not values:
        return None, None
    ordered = sorted(values)
    p90 = ordered[int(len(ordered) * 0.9)] if len(ordered) > 1 else ordered[0]
    return st.mean(values), p90


def black_diag_summary(diags):
    cause_names = ("shown0", "noimg", "int0", "begin", "present")
    sums = {name: 0.0 for name in cause_names}
    max_consec = None
    present = False
    for fields, _reason in diags:
        for name in cause_names:
            key = "black_" + name
            if key in fields:
                sums[name] += fields[key]
                present = True
        if "black_consec" in fields:
            value = fields["black_consec"]
            max_consec = value if max_consec is None else max(max_consec, value)
            present = True
    if not present:
        return ""
    bits = []
    if max_consec is not None:
        bits.append(f"racha max {max_consec:.0f}/150")
    causes = [f"{name} {sums[name]:.0f}" for name in cause_names if sums[name] > 0]
    if causes:
        bits.append("causas " + ", ".join(causes))
    return "; diag " + ", ".join(bits) if bits else ""


def parse_mtvu(line):
    vu = MTVU_VU_BUSY_RE.search(line)
    mpg = MPG_TOTAL_RE.search(line)
    if "[mtvu]" in line:
        stalls = MTVU_STALLS_RE.search(line)
        packed = MTVU_PACKED_RE.search(line)
        return {
            "vu_busy": float(vu.group(1)) if vu else None,
            "mpg_same_total": (int(mpg.group(1)), int(mpg.group(2))) if mpg else None,
            "ringstalls": int(stalls.group(1)) if stalls else None,
            "packed": (int(packed.group(1)), int(packed.group(2))) if packed else None,
        }
    # Current pre-Ronda-7 visibility for the MPG fix is the cumulative
    # "vu1 mpg same=<same>/<total>" fragment inside [eefast]. Accept it as an
    # MPG-only sample; it carries no vu_busy measurement.
    if "[eefast]" in line and mpg:
        return {"vu_busy": None, "mpg_same_total": (int(mpg.group(1)), int(mpg.group(2)))}
    return None


def fmt_ms(mean, p90):
    if mean is None:
        return "sin datos"
    return f"{mean:.0f}/{p90:.0f} ms/s"


def report_disc(boot):
    # One sample per emulated second. An idle drive alone says nothing
    # about progress in the game. Require a pending transfer at the same LSN.
    samples = []
    for line in boot:
        if "[cdvd]" not in line:
            continue
        row = {k: int(v) for k, v in re.findall(r"\b(\w+)=(-?\d{1,10})\b", line) if k in CDVD_FIELDS}
        if row.keys() == CDVD_FIELDS:
            samples.append(row)
    if not samples:
        return ""
    sectors, retries, failures, past_end = (sum(row[k] for row in samples)
                                           for k in ("sectors", "retries", "failures", "past_end"))
    print("\n== CDVD ==")
    print(f"sectores transferidos={sectors} reintentos={retries} fallos={failures} fuera de rango={past_end}")
    errors = [row for row in samples if row["failures"] or row["past_end"]]
    if errors:
        print(f"último sector con error={errors[-1]['last_failure_lsn']} límite={errors[-1]['limit']}")
    tail = 0
    last_lsn = samples[-1]["lsn"]
    for row in reversed(samples):
        if row["sectors"] or row["waiting_dma"] != 1 or row["lsn"] != last_lsn or row["remaining"] <= 0:
            break
        tail += 1
    if tail >= 2:
        return f"CDVD sigue esperando DMA en el sector {last_lsn} durante {tail} muestras sin transferencias."
    if failures:
        return "CDVD agotó los reintentos de lectura. Comprueba la imagen y el almacenamiento."
    return ""


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    d = sys.argv[1]
    boot = read_lines(os.path.join(d, "boot.log"))
    stderr = read_lines(os.path.join(d, "stderr.log"))
    if not boot:
        print(f"no hay boot.log en {d}")
        return 1

    # --- velocidad por segundo (eecy) ---
    ev = []
    for l in boot:
        m = EECY_RE.search(l)
        if m:
            state = int(m.group(2)) if m.group(2) is not None else None
            ev.append((int(m.group(1)), state, int(m.group(3))))
    speeds = []
    dropped_jump = 0
    dropped_pause = 0
    for i in range(1, len(ev)):
        dt = ev[i][0] - ev[i - 1][0]
        if dt <= 0:
            continue
        sp = (ev[i][2] - ev[i - 1][2]) / dt / EE_CYCLES_PER_SECOND * 100
        # state other than 2 is paused (or unknown-not-running). A missing state
        # stays in, so logs from before the state field still analyse.
        if ev[i][1] not in (None, 2):
            dropped_pause += 1
            continue
        if sp < 0 or sp > MAX_BELIEVABLE_SPEED:
            dropped_jump += 1
            continue
        speeds.append((ev[i][0], sp))

    print("== VELOCIDAD ==")
    if speeds:
        sp = [s[1] for s in speeds]
        exigentes = [s for s in speeds if s[1] < 97]
        holgados = [s for s in speeds if s[1] >= 99.5]
        print(f"muestras: {len(sp)} | media global {st.mean(sp):.1f}% | min {min(sp):.0f}%")
        print(f"segundos exigentes (<97%): {len(exigentes)}"
              + (f" | su media {st.mean([s[1] for s in exigentes]):.1f}%" if exigentes else ""))
        print(f"segundos holgados (>=99.5%): {len(holgados)}")
        # segundos a 0% sostenidos = pausa/emulacion detenida, no tirones: se excluyen del analisis
        pausa = [s for s in speeds if s[1] < 1.0]
        jugando = [s for s in speeds if s[1] >= 1.0]
        if pausa:
            print(f"segundos a ~0% (pausa o emulacion detenida): {len(pausa)} — excluidos del analisis de tirones")
        if jugando:
            exig_j = [s for s in jugando if s[1] < 97]
            if exig_j != exigentes:
                print(f"segundos exigentes JUGANDO (<97%, sin pausas): {len(exig_j)}"
                      + (f" | su media {st.mean([s[1] for s in exig_j]):.1f}%" if exig_j else ""))
            peor = min(jugando, key=lambda s: s[1])
            print(f"peor segundo jugando: t+{peor[0]}s a {peor[1]:.0f}%")
        elif exigentes:
            peor = min(speeds, key=lambda s: s[1])
            print(f"peor segundo: t+{peor[0]}s a {peor[1]:.0f}%")
    else:
        print("sin lineas eecy (¿la sesion fue muy corta?)")
    if dropped_jump:
        print(f"saltos de eecy descartados (carga de estado u otro corte del contador): {dropped_jump}")
    if dropped_pause:
        print(f"segundos con la VM en pausa (state!=2): {dropped_pause} — excluidos del analisis")

    # Las lineas [pgs], [pgs-ts] y [threads] no llevan timestamp propio. Se recorre boot.log
    # en orden y se marca si caen dentro de una pausa. Ademas, la primera ventana tras
    # "vm resumed" cubre vsyncs anteriores a la reanudacion (el contador es de 50 vsyncs),
    # asi que tambien se excluye para no atribuir el menu de pausa al combate.
    paused = False
    exclude_next_pgs_window = False
    exclude_next_thread = False
    current_pgs_window_excluded = False
    line_state = []
    pause_stats = {"pgs_windows": 0, "threads": 0, "diags": 0}
    boot_t = None
    for l in boot:
        stamp = BOOT_T_RE.search(l)
        if stamp:
            boot_t = int(stamp.group(1))
        if "[pause] opened" in l:
            paused = True
        elif "[pause] vm resumed" in l:
            paused = False
            exclude_next_pgs_window = True
            exclude_next_thread = True

        pgs_window = "[pgs] last " in l
        pgs_ts = "[pgs-ts]" in l
        thread_line = "[threads]" in l
        diag_line = "[pgs-diag]" in l
        excluded = False
        if pgs_window:
            excluded = paused or exclude_next_pgs_window
            exclude_next_pgs_window = False
            current_pgs_window_excluded = excluded
            if excluded:
                pause_stats["pgs_windows"] += 1
        elif pgs_ts:
            excluded = paused or current_pgs_window_excluded
        elif thread_line:
            excluded = paused or exclude_next_thread
            exclude_next_thread = False
            if excluded:
                pause_stats["threads"] += 1
        elif diag_line:
            excluded = paused
            if excluded:
                pause_stats["diags"] += 1
        line_state.append((l, excluded, boot_t))

    disc_alert = report_disc(boot)

    # --- cargas de hilos ---
    th = []
    th_excluded = 0
    for l, excluded, boot_t in line_state:
        if "[threads]" not in l:
            continue
        parsed = parse_threads(l)
        if not parsed:
            continue
        if excluded:
            th_excluded += 1
            continue
        th.append((parsed, boot_t))
    gs_saturated = False
    vsyncq_hi = False
    vsyncq_vals = []
    wgs = None
    print("\n== HILOS (ms por segundo) ==")
    if th:
        values = [t[0] for t in th]
        print(f"gs_idle:    {pct_stats([t[0] for t in values])}")
        print(f"ee_waitgs:  {pct_stats([t[1] for t in values])}")
        print(f"ringfull:   {pct_stats([t[2] for t in values])}")
        print(f"ee_waitvu:  {pct_stats([t[3] for t in values])}")
        print(f"ee_vuring:  {pct_stats([t[4] for t in values])}")
        vsyncq_all = [t[5] for t in values if t[5] is not None]
        if vsyncq_all:
            print(f"ee_vsyncq:  {pct_stats(vsyncq_all)}")
        gpu_window_all = [t[10] for t in values if len(t) > 10 and t[10] is not None]
        if gpu_window_all:
            print(f"gpu_window: {pct_stats(gpu_window_all)}")
        gpu_worksum_all = [t[9] for t in values if len(t) > 9 and t[9] is not None and t[9] >= 0]
        if gpu_worksum_all:
            print(f"gpu_worksum: {pct_stats(gpu_worksum_all)} (suma de etapas GPU; puede solapar)")
        # The whole-session median hides a saturated GS: full-speed seconds sit
        # at hundreds of ms idle, and the slow seconds sit at ~0. The verdict
        # has to look at the seconds that are actually below 97%.
        slow_values = []
        for parsed, bt in th:
            sp = speed_near(speeds, bt)
            if sp is not None and 1.0 <= sp < 97:
                slow_values.append(parsed)
        if slow_values:
            print(f"en segundos exigentes (<97%): n={len(slow_values)} | "
                  f"gs_idle {pct_stats([t[0] for t in slow_values])} | "
                  f"ee_waitgs {pct_stats([t[1] for t in slow_values])}")
            slow_vq = [t[5] for t in slow_values if t[5] is not None]
            if slow_vq:
                print(f"  ee_vsyncq en esos segundos: {pct_stats(slow_vq)}")
        pool = slow_values if slow_values else values
        wgs = st.mean([t[1] for t in pool])
        gs_idle_mean = st.mean([t[0] for t in pool])
        gs_idle_med = st.median([t[0] for t in pool])
        vsyncq_vals = [t[5] for t in pool if t[5] is not None]
        # gs_idle under 50 ms means the GS thread is saturated. ee_vsyncq is where
        # the EE waits for that GS, not ee_waitgs.
        gs_saturated = gs_idle_mean < 50 or gs_idle_med < 50
        # A handful of pipeline stalls can dominate the mean even when the GS
        # is idle for most of the run. Keep the peaks visible, but don't
        # diagnose sustained queue pressure from isolated spikes.
        vsyncq_hi = bool(vsyncq_vals) and st.median(vsyncq_vals) >= 5
        if vsyncq_vals and not vsyncq_hi and st.mean(vsyncq_vals) >= 5:
            print(f"picos de vsyncq: max {max(vsyncq_vals):.1f} ms; sin espera sostenida")
        if wgs < 5 and (gs_saturated or vsyncq_hi):
            why = []
            if gs_saturated:
                why.append(gs_saturation_note(gs_idle_mean, gs_idle_med))
            if vsyncq_hi:
                why.append("el EE espera en vsyncq")
            print("lectura: ee_waitgs bajo, pero " + " y ".join(why) + ". Contrastar con VU y pgsts.")
        elif wgs < 5:
            print("lectura: el EE casi no espera al GS -> si la velocidad baja, el cuello es el propio EE (CPU) o la GPU")
    else:
        print("sin lineas [threads] fuera de pausa")
    if th_excluded:
        print(f"muestras de hilos excluidas por pausa/transicion: {th_excluded}")

    # --- pgs por ventana ---
    pgs = []
    pgs_excluded = 0
    for l, excluded, _boot in line_state:
        m = re.search(r"\[pgs\] last (\d+) vsyncs: shown=(\d+).*?render_passes=(\d+)", l)
        if m:
            if excluded:
                pgs_excluded += 1
                continue
            pgs.append(tuple(int(x) for x in m.groups()))
    print("\n== PGS ==")
    if pgs:
        rp = [x[2] / x[0] for x in pgs]
        sh = [x[1] / x[0] for x in pgs]
        print(f"ventanas: {len(pgs)} | render_passes/vsync media {st.mean(rp):.1f} max {max(rp):.1f}")
        print(f"shown/vsync media {st.mean(sh):.2f} (0.5 = cap interno 25fps en PAL50, 1.0 = 50fps)")
    else:
        print("sin lineas [pgs] fuera de pausa (¿renderer hardware o sesion corta?)")
    if pgs_excluded:
        print(f"ventanas PGS excluidas por pausa/transicion: {pgs_excluded}")

    # --- timestamps gpu por pasada (flag pgsts) ---
    # [pgs-ts] is GPU milliseconds accumulated over 50 emulated vsyncs, not over
    # one wall second. At 64% speed those 50 vsyncs take ~1.56 s of wall time.
    ts_windows = []
    ts_excluded = 0
    for l, excluded, bt in line_state:
        m = PGS_TS_RE.search(l)
        if not m:
            continue
        if excluded:
            ts_excluded += 1
            continue
        fields = {name: float(val) for name, val in PGS_FIELD_RE.findall(m.group(1))}
        ts_windows.append({"fields": fields, "boot_t": bt, "source": "boot"})
    # Normally [pgs-ts] is on stdout/boot.log. stderr has no shared order with
    # the pause markers or the [boot] t+Ns clock; those windows stay in the raw
    # totals and are called out.
    ts_stderr = 0
    for l in stderr:
        m = PGS_TS_RE.search(l)
        if not m:
            continue
        fields = {name: float(val) for name, val in PGS_FIELD_RE.findall(m.group(1))}
        ts_windows.append({"fields": fields, "boot_t": None, "source": "stderr"})
        ts_stderr += 1
    attach_wall_time(ts_windows, speeds)
    print("\n== GPU POR PASADA (pgsts) ==")
    wall_mean = None
    wall_p90 = None
    if ts_windows:
        acum = {}
        wall_fields = {}
        raw_totals = []
        wall_totals = []
        dts = []
        for w in ts_windows:
            total = sum(w["fields"].values())
            w["raw"] = total
            raw_totals.append(total)
            for name, val in w["fields"].items():
                acum.setdefault(name, []).append(val)
            if w["dt_wall"]:
                scale = 1.0 / w["dt_wall"]
                wall_totals.append(total * scale)
                dts.append(w["dt_wall"])
                for name, val in w["fields"].items():
                    wall_fields.setdefault(name, []).append(val * scale)
        n_eecy = sum(1 for w in ts_windows if w["dt_source"] == "eecy")
        n_stamp = sum(1 for w in ts_windows if w["dt_source"] == "t+")
        print(f"ventanas con datos: {len(ts_windows)} "
              f"(ms de GPU por 50 vsyncs emulados, no por segundo de pared)")
        if n_eecy or n_stamp:
            print(f"normalizacion: {n_eecy} ventanas por velocidad eecy "
                  f"(50 vsyncs = 1 s emulado), {n_stamp} por reloj t+")
        for name, vals in sorted(acum.items(), key=lambda kv: -st.mean(kv[1])):
            line = f"  {name}: {pct_stats(vals)} ms/50 vsyncs"
            if wall_fields.get(name):
                line += f" | media {st.mean(wall_fields[name]):.0f} ms/s pared"
            print(line)
        raw_mean = st.mean(raw_totals)
        wall_mean = st.mean(wall_totals) if wall_totals else None
        wall_p90 = None
        if wall_totals:
            ordered = sorted(wall_totals)
            wall_p90 = ordered[int(len(ordered) * 0.9)] if len(ordered) > 1 else ordered[0]
        if wall_mean is None:
            print(f"  TOTAL GPU: {raw_mean:.0f} ms/50 vsyncs | sin velocidad ni reloj t+ para ms/s pared")
        else:
            dt_mean = st.mean(dts)
            print(f"  TOTAL GPU: {raw_mean:.0f} ms/50 vsyncs | {wall_mean:.0f} ms/s pared "
                  f"({wall_mean / 10:.0f}% GPU ocupada, {dt_mean:.2f} s de pared por 50 vsyncs)"
                  f" | p90 {wall_p90:.0f} ms/s pared")
        if len(wall_totals) != len(raw_totals):
            print(f"  ventanas sin velocidad para normalizar: {len(raw_totals) - len(wall_totals)}")
        measured_gpu = 0.0
        measured_dt = 0
        prev_stamp = None
        for w in ts_windows:
            if w["source"] != "boot" or w["boot_t"] is None:
                continue
            if prev_stamp is not None and w["boot_t"] > prev_stamp:
                measured_gpu += w["raw"]
                measured_dt += w["boot_t"] - prev_stamp
            prev_stamp = w["boot_t"]
        if measured_dt > 0:
            print(f"  reloj t+ (dt entero entre ventanas): {measured_gpu / measured_dt:.0f} ms/s "
                  f"sobre {measured_dt}s de pared")
        # The mean mixes easy 1x seconds with the heavy ones. The advice follows
        # the p90 window, which is what a higher SSAA setting has to survive.
        busy = wall_p90 if wall_p90 is not None else (wall_mean if wall_mean is not None else raw_mean)
        print(gpu_lectura(busy, wall_mean is not None, demanding=wall_p90 is not None))
    else:
        print("sin datos fuera de pausa — activa /data/caliza/flags/pgsts y repite una sesion de combate")
    if ts_excluded:
        print(f"ventanas pgsts excluidas por pausa/transicion: {ts_excluded}")
    if ts_stderr:
        print(f"aviso: {ts_stderr} ventanas pgsts venian por stderr y no se pueden cruzar con pausas")

    # --- MTVU / VU (optional, future [threads] lines remain compatible) ---
    mtvu_samples = []
    mtvu_excluded = 0
    for l, excluded, _bt in line_state:
        parsed = parse_mtvu(l)
        if not parsed:
            continue
        if excluded:
            mtvu_excluded += 1
            continue
        mtvu_samples.append(parsed)
    for l in stderr:
        parsed = parse_mtvu(l)
        if parsed:
            mtvu_samples.append(parsed)
    if mtvu_samples:
        print("\n== MTVU/VU ==")
        vu_vals = [m["vu_busy"] for m in mtvu_samples if m["vu_busy"] is not None]
        if vu_vals:
            print(f"vu_busy: {pct_stats(vu_vals)} ms/s")
        stalls = [m["ringstalls"] for m in mtvu_samples if m.get("ringstalls") is not None]
        if stalls:
            print(f"MTVU ringstalls/s: {pct_stats(stalls)}")
        packed = [m["packed"] for m in mtvu_samples if m.get("packed")]
        hits = total = 0
        for (h0, n0), (h1, n1) in zip(packed, packed[1:]):
            if 0 <= h1 - h0 <= n1 - n0:
                hits += h1 - h0
                total += n1 - n0
        if total:
            print(f"VIF1 UNPACK directo: {hits}/{total} ({100 * hits / total:.1f}%), "
                  f"{total * 32 / 1048576:.2f} MiB menos de cabeceras en el anillo")
        mpg = [m["mpg_same_total"] for m in mtvu_samples if m["mpg_same_total"]]
        if len(mpg) >= 2:
            same_delta = mpg[-1][0] - mpg[0][0]
            total_delta = mpg[-1][1] - mpg[0][1]
            if total_delta > 0:
                print(f"mpg hit rate sesion: {same_delta * 100.0 / total_delta:.1f}% ({same_delta}/{total_delta})")
        elif mpg:
            print("mpg_total presente, pero solo una muestra: hit rate de sesion no calculable")
        if mtvu_excluded:
            print(f"muestras mtvu excluidas por pausa/transicion: {mtvu_excluded}")

    # --- black-screen guard, passive and event based ---
    black_lines = [l.strip() for l in boot + stderr if "[pgs-black]" in l]
    if black_lines:
        print(f"\n== PGS BLACK GUARD ({len(black_lines)}) ==")
        for l in black_lines[-8:]:
            print("  " + l[:150])

    # --- [pgs-diag], optional. Old logs omit the section entirely. ---
    diags = []
    for l, excluded, _boot in line_state:
        parsed = parse_diag(l)
        if not parsed:
            continue
        if excluded:
            continue
        diags.append(parsed)
    stderr_diags = 0
    for l in stderr:
        parsed = parse_diag(l)
        if not parsed:
            continue
        diags.append(parsed)
        stderr_diags += 1
    if diags:
        print("\n== PGS DIAG ==")
        print(f"muestras: {len(diags)}")
        present = {k for fields, _reason in diags for k in fields}
        ordered = [k for k in DIAG_ORDER if k in present]
        ordered += sorted(present - set(ordered))
        for key in ordered:
            vals = [fields[key] for fields, _reason in diags if key in fields]
            print(f"  {key}: {pct_stats(vals)}")
        reasons = {}
        for _fields, reason in diags:
            if not reason or reason.lower() in {"none", "-", "0"}:
                continue
            for part in re.split(r"[,|]", reason):
                part = part.strip()
                if not part:
                    continue
                # The renderer prints reasons=sub:N,tex:N,... (counts). A bare
                # token still counts as one, so older or partial lines parse.
                name, sep, num = part.partition(":")
                name = name.strip()
                if not name:
                    continue
                if sep:
                    try:
                        n = int(float(num))
                    except ValueError:
                        n = 1
                else:
                    n = 1
                if n:
                    reasons[name] = reasons.get(name, 0) + n
        if reasons:
            bits = [f"{name} x{n}" for name, n in sorted(reasons.items(), key=lambda kv: (-kv[1], kv[0]))]
            print("  reasons: " + ", ".join(bits))
        if pause_stats["diags"]:
            print(f"lineas pgs-diag excluidas por pausa: {pause_stats['diags']}")
        if stderr_diags:
            print(f"aviso: {stderr_diags} lineas pgs-diag venian por stderr y no se pueden cruzar con pausas")

    # --- stalls de compilacion y cache ---
    stalls = [l for l in stderr + boot if "Stalled" in l]
    cache_hits = [l for l in boot + stderr if "pipeline cache" in l.lower()]
    print("\n== COMPILACION DE PIPELINES ==")
    print(f"eventos 'Stalled': {len(stalls)}")
    if stalls[:3]:
        for l in stalls[:3]:
            print("  " + l.strip()[:150])
    for l in cache_hits[:4]:
        print("  cache: " + l.strip()[:150])

    # --- smarttune ---
    tune = [l for l in boot + stderr if "[smarttune]" in l]
    if tune:
        print("\n== SMARTTUNE ==")
        for l in tune[-12:]:
            print("  " + l.strip()[:150])

    # --- errores y cuelgues ---
    # errores serios: excluye contadores benignos tipo "failed=0", "errors=0", underruns de audio
    serious = re.compile(r"vk_device_lost|DEVICE_LOST|crash(?! handlers)|assert|segv|sigill|sigabrt|"
                         r"fatal|cannot |can't |^\s*\[?error|error:|failed(?!\s*=\s*0)\b(?!.*=0\b)", re.I)
    def benign(l):
        return ("perf-fallback" in l or "failed=0" in l or "errors=0" in l or
                "crash handlers" in l or "underruns" in l or "maps_fail=0" in l or
                re.search(r"\bfailed=0\b", l))
    err = [l for l in boot + stderr if serious.search(l) and not benign(l)]
    print(f"\n== ERRORES ({len(err)}) ==")
    for l in err[:8]:
        print("  " + l.strip()[:150])

    # Compact operator-facing summary. Keep it fixed at ten lines so long logs
    # still end in a readable decision block.
    print("\n== RESUMEN 10 LINEAS ==")
    if speeds:
        sp_mean = st.mean([x[1] for x in speeds])
        sp_min = min(x[1] for x in speeds)
        print(f"1. velocidad: media {sp_mean:.0f}% min {sp_min:.0f}% muestras {len(speeds)}")
    else:
        print("1. velocidad: sin datos")
    ee_busy_vals = [t[0][6] for t in th if len(t[0]) > 6 and t[0][6] is not None]
    if ee_busy_vals:
        em, ep = mean_p90(ee_busy_vals)
        ee_txt = fmt_ms(em, ep)
    elif th:
        # Fallback from legacy counters: idle inference is deliberately marked
        # as approximate because EE idle can also be a throttle.
        vals = []
        for t, _bt in th:
            waits = t[1] + t[2] + t[3] + t[4] + (t[5] or 0.0) + (t[7] or 0.0)
            vals.append(max(0.0, min(1000.0, 1000.0 - waits)))
        em, ep = mean_p90(vals)
        ee_txt = fmt_ms(em, ep) + " aprox"
    else:
        ee_txt = "sin datos"
    print(f"2. EE CPU: {ee_txt}")
    vu_vals = [m["vu_busy"] for m in mtvu_samples if m["vu_busy"] is not None]
    if vu_vals:
        vm, vp = mean_p90(vu_vals)
        mpg_txt = ""
        mpg = [m["mpg_same_total"] for m in mtvu_samples if m["mpg_same_total"]]
        if len(mpg) >= 2 and mpg[-1][1] > mpg[0][1]:
            mpg_txt = f" mpg {(mpg[-1][0] - mpg[0][0]) * 100.0 / (mpg[-1][1] - mpg[0][1]):.0f}%"
        print(f"3. VU: busy {fmt_ms(vm, vp)}{mpg_txt}")
    else:
        print("3. VU: sin datos [mtvu]")
    if th:
        gs_cpu_vals = [max(0.0, 1000.0 - t[0][0]) for t in th]
        gm, gp = mean_p90(gs_cpu_vals)
        print(f"4. GS CPU: busy {fmt_ms(gm, gp)} (1000-gs_idle)")
    else:
        print("4. GS CPU: sin datos")
    gpu_vals = [t[0][8] for t in th if len(t[0]) > 8 and t[0][8] is not None and t[0][8] >= 0]
    if gpu_vals:
        gm, gp = mean_p90(gpu_vals)
        suffix = ""
        worksum_vals = [t[0][9] for t in th
                        if len(t[0]) > 9 and t[0][9] is not None and t[0][9] >= 0]
        if worksum_vals:
            wm, wp = mean_p90(worksum_vals)
            overlap_seen = any(len(t[0]) > 11 and t[0][11] is not None for t in th)
            overlap_txt = ""
            if overlap_seen:
                overlap_n = sum(1 for t in th
                                if len(t[0]) > 11 and t[0][11] is not None and t[0][11] >= 0.5)
                overlap_txt = f", overlap {overlap_n}/{len(worksum_vals)}"
            suffix = f" (suma etapas {fmt_ms(wm, wp)}{overlap_txt}, busy clampado)"
        print(f"5. GPU: busy {fmt_ms(gm, gp)} real{suffix}")
    elif wall_mean is not None:
        print(f"5. GPU: busy {wall_mean:.0f}/{wall_p90:.0f} ms/s (estimado desde pgsts)")
    else:
        print("5. GPU: sin medicion real; gpu_busy_ms ausente/desconocido y pgsts off")
    def diag_mean(name):
        vals = [fields[name] for fields, _r in diags if name in fields]
        return st.mean(vals) if vals else None
    if diags:
        parts = []
        for label, key in (("simplefam", "simplefam_disp"), ("fastmsaa", "fastmsaa_disp"), ("qclear", "qclear_disp")):
            val = diag_mean(key)
            if val is not None:
                parts.append(f"{label} {val:.1f}/ventana")
        print("6. PGS shading: " + (", ".join(parts) if parts else "sin contadores nuevos"))
        pc_parts = []
        for label, key in (("prim", "pc_prims"), ("rp", "pc_rp"), ("img", "pc_img"),
                           ("scratch", "pc_scratch"), ("copies", "pc_copies"), ("pal", "pc_pal")):
            val = diag_mean(key)
            if val:
                pc_parts.append(f"{label} {val:.1f}")
        print("7. pressure causes: " + (", ".join(pc_parts) if pc_parts else "ninguna dominante"))
    else:
        print("6. PGS shading: sin [pgs-diag]")
        print("7. pressure causes: sin [pgs-diag]")
    black_alerts = [l for l in black_lines if "ALERT" in l]
    if black_alerts:
        black_status = f"ALERTA ({len(black_alerts)} eventos); ultimo: {black_alerts[-1][:80]}"
    elif any("recovered" in l for l in black_lines):
        black_status = "hubo racha negra pero se recupero"
    else:
        black_status = "sin alertas"
    print(f"8. black guard: {black_status}{black_diag_summary(diags)}")
    vuring_med = st.median([t[4] for t in pool]) if th else 0.0
    vsyncq_med = st.median(vsyncq_vals) if vsyncq_vals else 0.0
    vu_saturated = bool(vu_vals) and st.median(vu_vals) >= 900.0
    gpu_unloaded = bool(gpu_vals) and st.median(gpu_vals) < 750.0
    gs_backpressure = (wgs is not None and wgs >= 5.0) or vsyncq_hi
    if vu_saturated and not gs_backpressure and (vuring_med >= 30.0 or gpu_unloaded):
        if gs_saturated:
            print("9. cuello probable: VU1/MTVU (+ EE), GS sin backpressure pero cerca del limite")
            print("10. accion: perfilar VU1/EE (ps4sampler) y probar mtvu4m/EECycleRate; GPU no saturada")
        else:
            print("9. cuello probable: VU1/MTVU (+ EE)")
            print("10. accion: perfilar VU1/EE (ps4sampler) antes de tocar GPU/resolucion")
    elif gs_saturated or vsyncq_hi:
        print("9. cuello probable: GS/GPU, no EE")
        print("10. accion: bajar resolucion/SSAA o revisar pcause + pgsts; no subir clocks EE a ciegas")
    elif wgs is not None and wgs < 5:
        print("9. cuello probable: EE CPU o limite de velocidad/throttle")
        print("10. accion: revisar ee_busy/ee_throttle y modo de CPU antes de tocar GS")
    else:
        print("9. cuello probable: indeterminado con los datos disponibles")
        print("10. accion: repetir combate con pgsts y, si esta disponible, gpu_busy/vu_busy")

    print("\n== VEREDICTO RAPIDO ==")
    if disc_alert:
        print(disc_alert)
    elif speeds and th:
        exig = [s[1] for s in speeds if 1.0 <= s[1] < 97]
        if not exig:
            print("velocidad completa en toda la sesion. Margen para subir calidad (Resolucion en el menu de pausa).")
        elif vu_saturated and not gs_backpressure and (vuring_med >= 30.0 or gpu_unloaded):
            note = " (hilo GS tambien cerca del limite sin bloquear a EE)" if gs_saturated else ""
            print(f"combate bajo de velocidad con VU1 saturado (mediana {st.median(vu_vals):.0f} ms/s, "
                  f"ee_vuring mediana {vuring_med:.0f} ms/s, ee_vsyncq mediana {vsyncq_med:.0f} ms/s){note}. "
                  "El cuello principal es VU1/MTVU + EE, no GPU.")
        elif wgs < 5 and not gs_saturated and not vsyncq_hi:
            print("combate bajo de velocidad + EE sin esperas = cuello EE. Prueba 'CPU speed mode' fast o Auto-tune.")
        elif gs_saturated or vsyncq_hi:
            bits = []
            if gs_saturated:
                bits.append(gs_saturation_note(gs_idle_mean, gs_idle_med))
            if vsyncq_hi:
                bits.append(f"ee_vsyncq_ms mediana {st.median(vsyncq_vals):.1f} ms (>=5; el EE espera en vsyncq, no en ee_waitgs)")
            print("combate bajo de velocidad, pero " + "; ".join(bits)
                  + ". No es un cuello de EE: el cuello es el GS/GPU. Mira pgsts.")
        else:
            print("el EE espera al GS en combate = cuello en el hilo GS/renderer. Mira pgsts para GPU.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
