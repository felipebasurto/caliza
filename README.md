# Caliza · Juegos de PS2 en PS4

[Buscar por juego, región o serial](pruebas.csv) · [Enviar una prueba](https://github.com/felipebasurto/caliza/issues/new?template=game-report.yml) · [Volver a Caliza](https://github.com/felipebasurto/caliza)

Cada fila corresponde a una versión del juego y unas condiciones de prueba. **Partida lenta** indica que el mando responde, pero la velocidad afecta al juego. Reservamos **Jugable** para una sesión con imagen, controles, audio y ritmo comprobados en una zona representativa. Un menú o un contador de fotogramas por sí solos no bastan.

| Juego y edición | ¿Se puede jugar? | Imagen y audio | Rendimiento | Ajustes probados | Fuente |
|---|---|---|---|---|---|
| The Simpsons: Hit & Run <br>Europa SLES-51897 | **Partida lenta** | Casa, calle y HUD visibles <br>Audio · Sin evaluar | 18,7 presentaciones/s · ≈38 % de velocidad | paraLLEl-GS 1× · MTVU sí · CPU normal · CHD USB <br>_Referencia_ | [Lab](https://github.com/felipebasurto/caliza/issues/17#issuecomment-7784609196) <br>Lab 00.12 · 384ebed |
| The Simpsons: Hit & Run <br>Europa SLES-51897 | **Bloqueo** | Cargando, sin START <br>Audio · Sin evaluar | Sin avance al menú | paraLLEl-GS y Vulkan 1× · Vulkan 3× con y sin MTVU · ISO <br>_Sin ganador_ | [Comunidad](https://github.com/felipebasurto/caliza/issues/17#issuecomment-7781847101) <br>11c6ae0 |
| Crash Twinsanity <br>Europa SLES-52568 | **Partida lenta** | Sin evaluar <br>Audio · Ralentizado | Bajadas según la zona | Vulkan y paraLLEl-GS 1× · Vulkan 3× CPU normal y rápida <br>_Sin ganador_ | [Comunidad](https://github.com/felipebasurto/caliza/issues/17#issuecomment-7781847101) <br>11c6ae0 |
| Crash Twinsanity <br>EE. UU. SLUS-20909 | **Partida lenta** | Buena según el jugador <br>Audio · Ralentizado | Ralentizaciones | Hardware 3× <br>_Sin comparar_ | [Comunidad](https://github.com/felipebasurto/caliza/issues/17) <br>0.6.0 |
| Ratchet & Clank 2: Locked and Loaded <br>Europa SCES-51607 | **Partida lenta** | Sin evaluar <br>Audio · Sin evaluar | 10–25 FPS según el jugador | Hardware 1× y 3× · ISO <br>_3× pareció algo mejor_ | [Comunidad](https://github.com/felipebasurto/caliza/issues/18) <br>v0.60 según el reporte |
| Burnout 3: Takedown <br>Europa  | **Por revisar** | Sin evaluar <br>Audio · Sin evaluar | Tramos lentos en el registro | MTVU sí · CPU normal <br>_Sin comparar_ | [Archivo](https://github.com/felipebasurto/caliza/blob/5406029505dfcf51cec41f1182e5b92697138a39/ps4/PERFORMANCE.md) <br>22c2431 |
| God of War II <br>Europa  | **Por revisar** | Sin evaluar <br>Audio · Sin evaluar | VU ocupada 998 ms/s en tramos lentos | MTVU sí · CPU normal <br>_Sin comparar_ | [Archivo](https://github.com/felipebasurto/caliza/blob/5406029505dfcf51cec41f1182e5b92697138a39/ps4/PERFORMANCE.md) <br>22c2431 |
| Grand Theft Auto: San Andreas <br>EE. UU. SLUS-20946 | **Por verificar** | Sin evaluar <br>Audio · Sin evaluar | ≈18 FPS citados | Sin datos <br>_Sin comparar_ | [Referencia histórica](https://github.com/felipebasurto/caliza/blob/5406029505dfcf51cec41f1182e5b92697138a39/ps4/COMPATIBILITY.md) <br>Anterior |
| Mortal Kombat: Shaolin Monks <br>EE. UU. SLUS-21087 | **Por verificar** | Sin evaluar <br>Audio · Sin evaluar | 15–27 FPS citados | Sin datos <br>_Sin comparar_ | [Referencia histórica](https://github.com/felipebasurto/caliza/blob/5406029505dfcf51cec41f1182e5b92697138a39/ps4/COMPATIBILITY.md) <br>Anterior |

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
