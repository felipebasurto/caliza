# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the public GitHub table from reviewed rows only."""
import csv
from pathlib import Path

root = Path(__file__).parent
with (root / "pruebas.csv").open(encoding="utf-8", newline="") as stream:
    rows = list(csv.DictReader(stream))
lines = ["""# Caliza · Juegos de PS2 en PS4

[Buscar por juego, región o serial](pruebas.csv) · [Enviar una prueba](https://github.com/felipebasurto/caliza/issues/new?template=game-report.yml) · [Volver a Caliza](https://github.com/felipebasurto/caliza)

Cada fila corresponde a una versión del juego y unas condiciones de prueba. **Partida lenta** indica que el mando responde, pero la velocidad afecta al juego. Reservamos **Jugable** para una sesión con imagen, controles, audio y ritmo comprobados en una zona representativa. Un menú o un contador de fotogramas por sí solos no bastan.

| Juego y edición | ¿Se puede jugar? | Imagen y audio | Rendimiento | Ajustes probados | Fuente |
|---|---|---|---|---|---|"""]
for row in rows:
    if None in row or any(v is None or '|' in v or '\n' in v for v in row.values()):
        raise ValueError(f"Revisa la fila {row}")
    lines.append(('| {Juego} <br>{Región} {Serial} | **{Estado}** | {Imagen} <br>Audio · {Audio} | '
                  '{Rendimiento} | {Ajustes} <br>_{Preferencia}_ | [{Fuente}]({Enlace}) <br>{Versión} |').format_map(row))
lines.append("""
## The Simpsons: Hit & Run · Europa

Con la versión de diagnóstico de Lab se pudo empezar una partida y mover a Homer. En otra PS4 con una versión anterior se quedó en «Cargando». La causa sigue abierta. Las capturas muestran las dos escenas comprobadas al recuperar un estado de Lab.

| Patio de casa | Carrera por la calle |
|---|---|
| ![Homer y Marge en el patio](capturas/SLES-51897/casa.png) | ![Homer corriendo junto al autobús](capturas/SLES-51897/calle.png) |

La medición en movimiento suma 14,04 segundos de una partida iniciada desde el menú, sin perfilador. El contador de presentaciones puede repetir imágenes. La velocidad se estima con los ciclos de la CPU emulada en modo normal.

## Cómo leer y actualizar la lista

- **Referencia** identifica un ajuste que permitió llegar a la escena. Solo recomendamos una configuración después de comparar la misma ruta y versión con imagen, audio y velocidad equivalentes o mejores.
- **Comunidad** recoge lo observado por el jugador. **Archivo** identifica registros de versiones antiguas. Las referencias históricas quedan pendientes de comprobar.
- En [pruebas.csv](pruebas.csv) se pueden consultar la consola, versión, CRC, observaciones y próxima prueba. Los campos vacíos indican datos desconocidos. Conserva los resultados contradictorios.
- Añade una fila por prueba revisada, enlaza la evidencia pública y ejecuta `python3 generar.py` en esta rama. Revisa las capturas antes de compartirlas. No publiques registros privados, partidas, BIOS ni imágenes de disco.
""")
(root / "README.md").write_text("\n".join(lines), encoding="utf-8")

