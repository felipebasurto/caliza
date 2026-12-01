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

    # Las lineas [pgs], [pgs-ts] y [threads] no llevan timestamp propio. Se recorre boot.log
    # en orden y se marca si caen dentro de una pausa. Ademas, la primera ventana tras
    # "vm resumed" cubre vsyncs anteriores a la reanudacion (el contador es de 50 vsyncs),
    # asi que tambien se excluye para no atribuir el menu de pausa al combate.
    paused = False
    exclude_next_pgs_window = False
    exclude_next_thread = False
    current_pgs_window_excluded = False
    line_state = []
    pause_stats = {"pgs_windows": 0, "threads": 0}
    for l in boot:
        if "[pause] opened" in l:
            paused = True
        elif "[pause] vm resumed" in l:
            paused = False
            exclude_next_pgs_window = True
            exclude_next_thread = True

        pgs_window = "[pgs] last " in l
        pgs_ts = "[pgs-ts]" in l
        thread_line = "[threads]" in l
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
        line_state.append((l, excluded))

    # --- cargas de hilos ---
    th = []
    th_excluded = 0
    for l, excluded in line_state:
        if "[threads]" not in l:
            continue
        m = re.search(r"gs_idle_ms=([\d.]+).*?ee_waitgs_ms=([\d.]+).*?ee_ringfull_ms=([\d.]+).*?ee_waitvu_ms=([\d.]+).*?ee_vuring_ms=([\d.]+)", l)
        if m:
            if excluded:
                th_excluded += 1
                continue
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
        print("sin lineas [threads] fuera de pausa")
    if th_excluded:
        print(f"muestras de hilos excluidas por pausa/transicion: {th_excluded}")

    # --- pgs por ventana ---
    pgs = []
    pgs_excluded = 0
    for l, excluded in line_state:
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
    ts = []
    ts_excluded = 0
    for l, excluded in line_state:
        m = re.search(r"\[pgs-ts\] gpu ms: (.+)", l)
        if m:
            if excluded:
                ts_excluded += 1
                continue
            ts.append(m.group(1))
    # Normalmente [pgs-ts] va a stdout/boot.log. Si aparece en stderr no hay orden compartido
    # para cruzarlo con las pausas; se conserva y se dice explicitamente.
    ts_stderr = []
    for l in stderr:
        m = re.search(r"\[pgs-ts\] gpu ms: (.+)", l)
        if m:
            ts_stderr.append(m.group(1))
    ts.extend(ts_stderr)
    print("\n== GPU POR PASADA (pgsts) ==")
    if ts:
        # formato real: "[pgs-ts] gpu ms: shading=12.3 binning=4.5 ..." -> ms ACUMULADOS
        # por ventana de ~50 vsyncs (~1 s). ms/frame = valor / frames_mostrados de esa ventana.
        acum = {}
        for row in ts:
            for name, val in re.findall(r"([a-z_]+)=([\d.]+)", row):
                acum.setdefault(name, []).append(float(val))
        print(f"ventanas con datos: {len(ts)} (valores = ms de GPU por ventana de ~1 s)")
        for name, vals in sorted(acum.items(), key=lambda kv: -st.mean(kv[1])):
            print(f"  {name}: {pct_stats(vals)} ms/ventana")
        if acum:
            total = sum(st.mean(v) for v in acum.values())
            print(f"  TOTAL GPU por ventana: {total:.0f} ms de cada ~1000 ms ({total/10:.0f}% del tiempo GPU)")
            if total < 400:
                print("  lectura: GPU muy holgada -> el SSAA alto probablemente entra; el cuello es CPU")
            elif total < 800:
                print("  lectura: GPU ocupada a medias -> SSAA 2x posible, 3x justo")
            else:
                print("  lectura: GPU cerca del limite -> subir SSAA costara velocidad")
    else:
        print("sin datos fuera de pausa — activa /data/caliza/flags/pgsts y repite una sesion de combate")
    if ts_excluded:
        print(f"ventanas pgsts excluidas por pausa/transicion: {ts_excluded}")
    if ts_stderr:
        print(f"aviso: {len(ts_stderr)} ventanas pgsts venian por stderr y no se pueden cruzar con pausas")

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
        exig = [s[1] for s in speeds if 1.0 <= s[1] < 97]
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
