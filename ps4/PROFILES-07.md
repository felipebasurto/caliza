# Caliza 0.7.0 · Nine PS4 game profiles

Match the disc ID first. In the companion panel open the game’s settings, select the renderer, set **Resolution to 1×** and turn **Multithreaded VU1 (MTVU) on**. Use **Emulated CPU speed** and **CPU cycle skip** from the table. Restart the game after changing renderer. These are per-game settings. Leave the global settings alone.

The profiles were selected after the package was built. Enter them manually on 0.7.0. The Recommended button in that package still has the earlier presets. If you see timing problems, stutter or crashes, try 100% CPU with skip Off first.

| PAL game | Disc ID | Renderer | CPU | Skip | FPS | VSync/s |
|---|---|---|---:|---|---:|---:|
| The Simpsons: Hit & Run | SLES-51897 | paraLLEl-GS | 75% | Mild | 37.70 | 36.22 |
| Need for Speed: Underground 2 | SLES-52725 | Vulkan | 75% | Mild | 13.24 | 29.47 |
| Rumble Racing | SLES-50120 | Vulkan | 100% | Off | 35.61 | 35.20 |
| God of War | SCES-53133 | paraLLEl-GS | 100% | Off | 47.03 | 47.15 |
| God of War II | SCES-54206 | paraLLEl-GS | 75% | Mild | 30.35 | 29.76 |
| Burnout 3: Takedown | SLES-52584 | paraLLEl-GS | 75% | Mild | 34.40 | 35.14 |
| Dragon Ball Z: Budokai Tenkaichi 3 | SLES-54945 | paraLLEl-GS | 100% | Off | 24.98 | 50.00 |
| FIFA Street 2 | SLES-53797 | paraLLEl-GS | 100% | Off | 25.26 | 24.41 |
| The Warriors | SLES-53443 | paraLLEl-GS | 100% | Off | 18.72 | 36.73 |

### What the numbers mean

Each row shows one short gameplay run on the same physical PS4 using package `e5a65b8`. FPS counts system presentations. VSync/s measures how fast the emulated game advances between VSyncs 40 and 240 after loading. The FPS window is about 18 seconds, 14 for Hit & Run and 7 for the Rumble Racing starting straight. The windows differ. A PAL game can reach its normal speed at 50 VSync/s while showing 25 different frames per second.

- **Hit & Run** reached 37.70 FPS on foot, up from 20.55 with normal CPU speed and skip Off on the same build. The checkpoint bypasses the reported pre-Start hang.
- **Underground 2** advanced faster on Vulkan. The race still looked choppy and the audio buffer ran low. The first capture after loading sometimes failed.
- **Rumble Racing** went from 29.34 to 35.61 FPS on the starting straight when switching from paraLLEl-GS to Vulkan.
- **God of War II** reached 30.35 FPS in arena combat, up from 26.36 with normal CPU speed and skip Off. The first capture after loading can be green. Keep the 2 MiB MTVU buffer.
- **The Warriors** remains slow. At the same settings, the December 16 build reached 19.61 FPS. Underground 2 with paraLLEl-GS at normal CPU speed also dropped from 13.29 to 12.00 FPS between builds.

These tests do not establish full-game compatibility or long-session stability. Please include the disc ID, settings and scene when reporting a problem. Keep raw logs, game files, pairing keys and save states private.
