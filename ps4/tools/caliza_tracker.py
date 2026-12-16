# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepare private review rows from Lab and Gym evidence, without contacting the console."""
import csv
import json
import math
import re
import sys

FIELDS = ("Juego Región Serial CRC Versión Consola Estado Imagen Audio Rendimiento "
          "Ajustes Preferencia Observación Fuente Enlace").split()


def settings(log, sample):
    values = []
    if sample.get("pgs") is True:
        values.append("paraLLEl-GS")
    if log.is_file() and not log.is_symlink():
        with log.open("rb") as stream:
            for line in stream:
                renderer = re.match(rb"\[boot\] renderer: (hardware|software) ", line)
                if renderer and sample.get("pgs") is False:
                    values.append(renderer[1].decode())
                perf = re.match(rb"\[boot\] runtime perf: EECycleRate=(-?\d+) EECycleSkip=(\d+) vuThread=([01]) ", line)
                if perf:
                    values.extend(["MTVU " + ("sí" if perf[3] == b"1" else "no"),
                                   f"EE rate {int(perf[1])} / skip {int(perf[2])}"])
                    break
    if sample.get("profile_ee_requested"):
        values.append("perfil EE solicitado")
    return " · ".join(values)


def draft(result, folder):
    game = result["game"]
    title = " ".join(game["title"].split())
    if title.startswith(("=", "+", "-", "@")):
        title = "'" + title
    serial = game["serial"]
    build = re.fullmatch(r"caliza-([0-9a-f]{7,40})", result["build"])
    sample = next((s for s in reversed(result["samples"]) if s.get("owned") and s.get("vm_running")
                   and s.get("build") == result["build"] and s.get("elf_crc") != "00000000"), {})
    crc = sample.get("elf_crc", "")
    hz = result.get("counter_hz")
    rate = f"{hz:.2f} VSync/s" if isinstance(hz, (int, float)) and math.isfinite(hz) and hz >= 0 else ""
    images = result["images"]
    visual = {"dark_samples": "Capturas oscuras", "identical_samples": "Capturas idénticas"}
    notes = ["Con estado" if result.get("loaded") else "Sin restauración confirmada",
             f"Capturas {len(images)}", f"Entradas enviadas {len(result['inputs'])}"]
    if result["verdict"] != "boot_progress" or not result.get("library_ready") or any(
            key in result for key in ("error", "recovery_error", "image_error", "log_error")):
        notes.append("Revisar incidencias")
    return [title, "", serial if re.fullmatch(r"[A-Z]{4}-[0-9]{5}", serial) else "",
            crc if re.fullmatch(r"[0-9A-F]{8}", crc) else "", build[1][:12] if build else "",
            "PS4", "Por revisar", visual.get(result["verdict"], "Sin evaluar"), "Sin evaluar", rate,
            settings(folder / "boot.log", sample), "Sin comparar", " · ".join(notes), "Lab", ""]


def export(root, stream):
    if not root.is_dir():
        raise ValueError("Lab evidence directory not found")
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(FIELDS)
    failures = 0
    for path in sorted(root.rglob("result.json")):
        if path.is_symlink():
            continue
        try:
            result = json.loads(path.read_bytes())
            if "library_ready" not in result:  # Gym also saves a record before launch.
                continue
            row = draft(result, path.parent)
        except (OSError, ValueError, KeyError, TypeError, AttributeError):
            failures += 1
            print(f"Skipped unreadable Lab result: {path.relative_to(root)}", file=sys.stderr)
            continue
        writer.writerow(row)
    return int(bool(failures))
