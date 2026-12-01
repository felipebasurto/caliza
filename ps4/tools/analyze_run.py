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
        m = re.search(r"\[boot\] t\+(\d+)s.*?eecy=(\d+)", l)
        if m:
            ev.append((int(m.group(1)), int(m.group(2))))
    speeds = []
    for i in range(1, len(ev)):
        dt = ev[i][0] - ev[i - 1][0]
        if dt > 0:
            speeds.append((ev[i][0], (ev[i][1] - ev[i - 1][1]) / dt / 294912000.0 * 100))

    print("== VELOCIDAD ==")
    if speeds:
        sp = [s[1] for s in speeds]
        exigentes = [s for s in speeds if s[1] < 97]
        holgados = [s for s in speeds if s[1] >= 99.5]
        print(f"muestras: {len(sp)} | media global {st.mean(sp):.1f}% | min {min(sp):.0f}%")
        print(f"segundos exigentes (<97%): {len(exigentes)}"
              + (f" | su media {st.mean([s[1] for s in exigentes]):.1f}%" if exigentes else ""))
        print(f"segundos holgados (>=99.5%): {len(holgados)}")
        if exigentes:
            peor = min(speeds, key=lambda s: s[1])
            print(f"peor segundo: t+{peor[0]}s a {peor[1]:.0f}%")
    else:
        print("sin lineas eecy (¿la sesion fue muy corta?)")

    # --- cargas de hilos ---
    th = []
    for l in boot:
        if "[threads]" not in l:
            continue
        m = re.search(r"gs_idle_ms=([\d.]+).*?ee_waitgs_ms=([\d.]+).*?ee_ringfull_ms=([\d.]+).*?ee_waitvu_ms=([\d.]+).*?ee_vuring_ms=([\d.]+)", l)
        if m:
            th.append(tuple(float(x) for x in m.groups()))
    print("\n== HILOS (ms por segundo) ==")
    if th:
        print(f"gs_idle:    {pct_stats([t[0] for t in th])}")
        print(f"ee_waitgs:  {pct_stats([t[1] for t in th])}")
        print(f"ringfull:   {pct_stats([t[2] for t in th])}")
        print(f"ee_waitvu:  {pct_stats([t[3] for t in th])}")
        print(f"ee_vuring:  {pct_stats([t[4] for t in th])}")
        wgs = st.mean([t[1] for t in th])
        if wgs < 5:
            print("lectura: el EE casi no espera al GS -> si la velocidad baja, el cuello es el propio EE (CPU) o la GPU")
    else:
        print("sin lineas [threads]")

    # --- pgs por ventana ---
    pgs = []
    for l in boot:
        m = re.search(r"\[pgs\] last (\d+) vsyncs: shown=(\d+).*?render_passes=(\d+)", l)
        if m:
            pgs.append(tuple(int(x) for x in m.groups()))
    print("\n== PGS ==")
    if pgs:
        rp = [x[2] / x[0] for x in pgs]
        sh = [x[1] / x[0] for x in pgs]
        print(f"ventanas: {len(pgs)} | render_passes/vsync media {st.mean(rp):.1f} max {max(rp):.1f}")
        print(f"shown/vsync media {st.mean(sh):.2f} (0.5 = cap interno 25fps en PAL50, 1.0 = 50fps)")
    else:
        print("sin lineas [pgs] (¿renderer hardware o sesion corta?)")

    # --- timestamps gpu por pasada (flag pgsts) ---
    ts = []
    for l in boot + stderr:
        m = re.search(r"\[pgs-ts\] (.+)", l)
        if m:
            ts.append(m.group(1))
    print("\n== GPU POR PASADA (pgsts) ==")
    if ts:
        # agrega por nombre de fase: "shading 4.2ms binning 1.1ms ..."
        acum = {}
        for row in ts:
            for name, val in re.findall(r"([A-Za-z_]+)=([\d.]+)ms", row):
                acum.setdefault(name, []).append(float(val))
        for name, vals in sorted(acum.items(), key=lambda kv: -st.mean(kv[1])):
            print(f"{name}: {pct_stats(vals)} ms/frame")
        total = sum(st.mean(v) for v in acum.values())
        print(f"GPU total aprox por frame: {total:.1f} ms (PAL frame = 20ms; >20 = GPU-bound)")
    else:
        print("sin datos — activa /data/caliza/flags/pgsts y repite una sesion de combate")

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

    print("\n== VEREDICTO RAPIDO ==")
    if speeds and th:
        exig = [s[1] for s in speeds if s[1] < 97]
        wgs = st.mean([t[1] for t in th])
        if exig and wgs < 5:
            print("combate bajo de velocidad + EE sin esperas = cuello EE. Prueba 'CPU speed mode' fast o Auto-tune.")
        if exig and wgs >= 5:
            print("el EE espera al GS en combate = cuello en el hilo GS/renderer. Mira pgsts para GPU.")
        if not exig:
            print("velocidad completa en toda la sesion. Margen para subir calidad (Resolucion en el menu de pausa).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
