# Caliza · PS2 games on PS4

[Search the full test log](tests.csv) · [Frame timings](timings.csv) · [Report a game](https://github.com/felipebasurto/caliza/issues/new?template=game-report.yml) · [Caliza source](https://github.com/felipebasurto/caliza)



## Vulkan and paraLLEl-GS on PS4 · Lab 00.13

Each pair uses the same gameplay checkpoint, CPU settings and timed inputs on firmware 14.00. Click an FPS value for its original screenshot. The last two numbers measure emulation speed, with 50 VSync/s as the PAL target.

| Game | Vulkan FPS | paraLLEl-GS FPS | Vulkan VSync/s | paraLLEl-GS VSync/s | Scene and visual check |
|---|---:|---:|---:|---:|---|
| Burnout 3: Takedown | [33.73](screenshots/SLES-52584/lab13-vk-retry.png) | [33.46](screenshots/SLES-52584/lab13-pg-retry.png) | 34.48 | 34.39 | Throttle only, EE −1 and skip 1 on both. Same bend and barrier contact. No meaningful renderer difference. |
| Dragon Ball Z: Budokai Tenkaichi 3 | [12.68](screenshots/SLES-54945/lab13-vk.png) | [25.04](screenshots/SLES-54945/lab13-pg.png) | 24.62 | 50.06 | Fight. Choose paraLLEl-GS for this scene. The PAL counter ran at full speed. Vulkan recovered from a missing first capture but ran at about half speed. |
| Rumble Racing | [32.4](screenshots/SLES-50120/lab13-vk-retry.png) | [28.06](screenshots/SLES-50120/lab13-pg-retry.png) | 32.03 | 27.94 | Starting straight. Vulkan was faster. Wait 1,000 VSyncs before restoring. Earlier restores lost the track and showed only the HUD on both. |
| The Simpsons: Hit & Run | [19.37](screenshots/SLES-51897/lab13-vk-retry.png) | [19.44](screenshots/SLES-51897/lab13-pg.png) | 19.29 | 19.37 | On foot. Wait 520 VSyncs before loading on either renderer. An early Vulkan load showed only sky. Both are slow at stock CPU settings. |
| FIFA Street 2 | [23.65](screenshots/SLES-53797/lab13-vk.png) | [24.15](screenshots/SLES-53797/lab13-pg.png) | 23.42 | 23.62 | Brazil vs England. Court, players and HUD visible on both. Small difference in match speed. |
| God of War | [44.44](screenshots/SCES-53133/lab13-vk.png) | [44.09](screenshots/SCES-53133/lab13-pg.png) | 43.92 | 43.16 | Ship combat. Both show the HUD, enemies and blade strikes. Close result. |
| God of War II | [25.98](screenshots/SCES-54206/lab13-vk.png) | [25.81](screenshots/SCES-54206/lab13-pg.png) | 24.85 | 24.85 | Arena combat. Green first capture on both. The next capture shows the arena and blade effects. Same emulation speed. |
| Need for Speed: Underground 2 | [12.55](screenshots/SLES-52725/lab13-vk-retry.png) | [13.29](screenshots/SLES-52725/lab13-pg.png) | 21.83 | 13.28 | Circuit race. Vulkan advanced faster despite lower displayed FPS. At about 12 seconds the car reached 34 mph versus 17 mph. Both remain slow. |
| The Warriors | [19.08](screenshots/SLES-53443/lab13-vk.png) | [19.61](screenshots/SLES-53443/lab13-pg.png) | 39.07 | 39.17 | Quick Rumble. The first Vulkan capture failed, then six frames showed the fight. Similar emulation speed, different fighter positions. |
| God of War II · EE −1, skip 1 | [26.37](screenshots/SCES-54206/lab13-vk-tuned.png) | [28.91](screenshots/SCES-54206/lab13-pg-tuned.png) | 29.28 | 27.31 | Arena combat. Higher VSync rate than stock on both. Green first capture persists. Neither reached full PAL speed. |
| God of War · EE −1, skip 1 | [43.37](screenshots/SCES-53133/lab13-vk-tuned.png) | [42.88](screenshots/SCES-53133/lab13-pg-tuned.png) | 42.88 | 42.35 | Ship combat. No benefit over the original CPU settings in this replay. Keep the standard rate. |
| Need for Speed: Underground 2 · EE −1, skip 1 | [13.07](screenshots/SLES-52725/lab13-vk-tuned.png) | [16.29](screenshots/SLES-52725/lab13-pg-tuned.png) | 30.08 | 17.08 | The race advanced faster on Vulkan, but movement remained choppy. paraLLEl-GS displayed more frames while progressing more slowly. |
| The Simpsons: Hit & Run · EE −1, skip 1 | [18.44](screenshots/SLES-51897/lab13-vk-tuned.png) | [35.89](screenshots/SLES-51897/lab13-pg-tuned.png) | 34.77 | 34.59 | Both advanced at similar speeds and reached the hedge. paraLLEl-GS presented nearly twice as many frames. Check for duplicate images before judging smoothness. |

[Renderer measurements](renderers.csv) · Display FPS covers 14–18 seconds after startup except for Rumble Racing, which uses 7 seconds on the starting straight before the car leaves the road. VSync/s uses emulated intervals 40–240 after restore, interpolated from counter samples. These short runs can diverge under timed input. Treat close results as ties. Audio and long sessions remain unchecked.

Lab 00.13 · `11a5775` · PKG SHA-256 `f1991d2afa613f6d828f7a345785e881185a311055a4f1d80852bfa0f608b1e2`

## On the console · 16 December 2026

Physical PS4 · firmware 14.00 · Caliza Lab 00.12 (`384ebed`) · European CHD releases on USB · paraLLEl-GS 1×. Screenshots are original console captures. In-game text reflects the language saved by each game.

| Scene | Game and progress | Presented FPS | Picture and controls | Settings and next check |
|---|---|---:|---|---|
| [![The Warriors](screenshots/SLES-53443/scene.png)](screenshots/SLES-53443/scene.png) | **The Warriors** <br>`SLES-53443` <br>Gameplay · Quick Rumble | **19.82** | Both fighters, health bar and player markers visible in a dark arena. Punches registered. | paraLLEl-GS 1× · MTVU on · normal EE <br>Use the fight checkpoint to skip team selection. |
| [![Need for Speed: Underground 2](screenshots/SLES-52725/scene.png)](screenshots/SLES-52725/scene.png) | **Need for Speed: Underground 2** <br>`SLES-52725` <br>Slow gameplay · circuit race | **12.05** | Speedometer climbed past 30 mph. Map, street lights and lap counter visible. | paraLLEl-GS 1× · MTVU on · normal EE <br>Use the race checkpoint. Too slow for comfortable racing. |
| [![God of War](screenshots/SCES-53133/scene.png)](screenshots/SCES-53133/scene.png) | **God of War** <br>`SCES-53133` <br>Gameplay · ship combat | **40.83** | The HUD appeared and the hit counter reached two during attacks. | paraLLEl-GS 1× · MTVU on · normal EE <br>Repeat from the ship to skip the opening movie. |
| [![FIFA Street 2](screenshots/SLES-53797/scene.png)](screenshots/SLES-53797/scene.png) | **FIFA Street 2** <br>`SLES-53797` <br>Gameplay · Brazil vs England | **24.81** | Players, court and HUD visible. Movement and a high pass registered. | paraLLEl-GS 1× · MTVU on · normal EE <br>Use the on-pitch checkpoint for repeat tests. |
| [![God of War II](screenshots/SCES-54206/scene.png)](screenshots/SCES-54206/scene.png) | **God of War II** <br>`SCES-54206` <br>Gameplay · combat | **25.92** | Arena and HUD visible. Attacks connected. One green frame immediately after restore. | paraLLEl-GS 1× · MTVU on · normal EE <br>Use the checkpoint and allow the renderer to settle. |
| [![Rumble Racing](screenshots/SLES-50120/second-copy.png)](screenshots/SLES-50120/second-copy.png) | **Rumble Racing** <br>`SLES-50120` <br>Gameplay · second copy | **29.13** | The same checkpoint loaded from the second catalog entry. Acceleration and lap timer worked. | paraLLEl-GS 1× · MTVU on · normal EE <br>Keep both runs separate. |
| [![The Simpsons: Hit & Run](screenshots/SLES-51897/scene.png)](screenshots/SLES-51897/scene.png) | **The Simpsons: Hit & Run** <br>`SLES-51897` <br>Slow gameplay · running | **19.23** | House, street and HUD visible. Running input worked. | paraLLEl-GS 1× · MTVU on · normal EE <br>Use a Lab checkpoint after startup. |
| [![Rumble Racing](screenshots/SLES-50120/grid.png)](screenshots/SLES-50120/grid.png) | **Rumble Racing** <br>`SLES-50120` <br>Gameplay · first lap | **30.72** | Cars, track, minimap and timer visible. The car accelerated across the line. | paraLLEl-GS 1× · MTVU on · normal EE <br>Repeat from the grid checkpoint. |
| [![Dragon Ball Z: Budokai Tenkaichi 3](screenshots/SLES-54945/scene.png)](screenshots/SLES-54945/scene.png) | **Dragon Ball Z: Budokai Tenkaichi 3** <br>`SLES-54945` <br>Gameplay · fight | **24.93** | Fighters, effects and HUD visible. The match timer advanced. | paraLLEl-GS 1× · MTVU on · normal EE <br>Test a full match and audio. |
| [![Burnout 3: Takedown](screenshots/SLES-52584/scene.png)](screenshots/SLES-52584/scene.png) | **Burnout 3: Takedown** <br>`SLES-52584` <br>Gameplay · driving | **34.45** | Road, traffic barriers, boost effects and HUD visible. Acceleration worked. | paraLLEl-GS 1× · MTVU on · EE -1, skip 1 <br>Use the race checkpoint. Keep the normal speed target. |

### Reading the results

FPS counts successful display presentations divided by measured wall time in the selected scene. A game can repeat images or skip duplicate frames. A PAL title can run at full speed while presenting 25 FPS. For exact windows, CRCs and test notes see [tests.csv](tests.csv).

**Gameplay** means a controllable scene was reached. **Menu**, **intro** and **loading** only describe the furthest verified screen. **Playable** requires sustained play, usable controls, acceptable pacing and verified audio. These short Lab checks did not assess sound. A setting that worked is a baseline until compared on the same route.

### Burnout 3 · Fast-forward check

The same race checkpoint and throttle input produced 34.45 FPS at the usual limit and 34.56 FPS with an 8× target. Both windows lasted 9.027 seconds with zero limiter wait. Both runs showed the same car at 128 km/h entering the bend. The later collision differed slightly, so this is a route comparison with no evidence of a meaningful gain. Loading the checkpoint skips the menus. Raising the speed target made little difference on this route.

### CPU settings · matched replays

On the same PS4 and build, each pair starts at the same checkpoint with the same timed controls, MTVU on and paraLLEl-GS at native resolution. The change is EE cycle rate 0 → −1 and cycle skip 0 → 1. [Measurements and frame counter times](tuning.csv).

| Game | Presented FPS · default → tuned | Emulated VSync/s · default → tuned | Review |
|---|---:|---:|---|
| The Simpsons: Hit & Run | [19.47](screenshots/SLES-51897/stock.png) → [35.56](screenshots/SLES-51897/tuned.png) | 19.36 → 34.11 | Homer ran farther and the camera reached the hedge. Promising, still below PAL speed. |
| Need for Speed: Underground 2 | [12.05](screenshots/SLES-52725/stock.png) → [15.65](screenshots/SLES-52725/tuned.png) | 12.00 → 16.51 | Car and HUD stayed visible. The race still runs slowly. |
| The Warriors | [19.82](screenshots/SLES-53443/stock.png) → [21.14](screenshots/SLES-53443/tuned.png) | 39.15 → 41.69 | Fight positions diverged. Keep defaults pending a repeat. |

The frame counter measures the same 200 emulated intervals from VSync 40 to 240 after the first post-load sample. Times are interpolated between Lab probes. Presentation rates use separate 15-second or 20-second windows aligned to the first capture. The captures show the same elapsed input time, so faster runs can show a different position. One trial per configuration. Audio and longer stability remain unchecked.

## Other evidence

| Game | Release | Result | Picture and sound | Performance | Setup | Source |
|---|---|---|---|---|---|---|
| The Simpsons: Hit & Run | Europe SLES-51897 | Slow gameplay | House, street and HUD visible <br>Audio · Unchecked | 18.7 presented FPS · ~38% speed | paraLLEl-GS 1× · MTVU on · normal EE · USB CHD | [Lab](https://github.com/felipebasurto/caliza/issues/17#issuecomment-7784609196) <br>Lab 00.12 · 384ebed |
| The Simpsons: Hit & Run | Europe SLES-51897 | Blocked | Loading screen before Start <br>Audio · Unchecked | No progress to title | paraLLEl-GS and Vulkan 1× · Vulkan 3× with and without MTVU · ISO | [Community](https://github.com/felipebasurto/caliza/issues/17#issuecomment-7781847101) <br>11c6ae0 |
| Crash Twinsanity | Europe SLES-52568 | Slow gameplay | Unchecked <br>Audio · Slow | Scene-dependent drops | Vulkan and paraLLEl-GS 1× · Vulkan 3× normal and fast CPU | [Community](https://github.com/felipebasurto/caliza/issues/17#issuecomment-7781847101) <br>11c6ae0 |
| Crash Twinsanity | USA SLUS-20909 | Slow gameplay | Good according to player <br>Audio · Slow | Slowdowns | Hardware 3× | [Community](https://github.com/felipebasurto/caliza/issues/17) <br>0.6.0 |
| Ratchet & Clank 2: Locked and Loaded | Europe SCES-51607 | Slow gameplay | Unchecked <br>Audio · Unchecked | 10–25 FPS reported | Hardware 1× and 3× · paraLLEl-GS retest · ISO | [Community](https://github.com/felipebasurto/caliza/issues/18) <br>v0.60 as reported |
| Siren 2 | Japan SCPS-15106 | Mostly playable tutorial | Distortion reported <br>Audio · Unchecked | Usually 30 FPS · brief dip below 20 · slow movies | Vulkan and paraLLEl-GS 1× · HDD ISO · widescreen | [Community](https://github.com/felipebasurto/caliza/issues/19) <br>0.6.0 |
| Gregory Horror Show | Japan SLPM-65324 | Slow movies | Unchecked <br>Audio · Unchecked | Movies ~25 FPS · tutorial ~60 FPS | Vulkan and paraLLEl-GS 1× · HDD ISO | [Community](https://github.com/felipebasurto/caliza/issues/20) <br>0.6.0 |
| Klonoa 2 | Japan SLPS-25033 | Slow gameplay | Unchecked <br>Audio · Unchecked | Vulkan ~23 FPS · paraLLEl-GS ~50 FPS | Vulkan and paraLLEl-GS 1× · HDD ISO | [Community](https://github.com/felipebasurto/caliza/issues/21) <br>0.6.0 |
| Super Monkey Ball Deluxe | Japan SLPM-65909 | Slow gameplay | Unchecked <br>Audio · Unchecked | ~20 FPS on both · faster at the goal | Vulkan and paraLLEl-GS 1× · HDD ISO | [Community](https://github.com/felipebasurto/caliza/issues/22) <br>0.6.0 |
| Scandal | Japan SCPS-15001 | Slow movies | Unchecked <br>Audio · Unchecked | Movies ~40 FPS · menus full speed | Vulkan and paraLLEl-GS 1× · HDD ISO | [Community](https://github.com/felipebasurto/caliza/issues/23) <br>0.6.0 |
| Dawn of Mana | Japan SLPM-66576 | Slow gameplay and movies | Unchecked <br>Audio · Unchecked | Tutorial ~20 FPS · slow intro on both | Vulkan and paraLLEl-GS 1× · HDD ISO | [Community](https://github.com/felipebasurto/caliza/issues/24) <br>0.6.0 |
| Burnout 3: Takedown | Europe  | Unverified | Unchecked <br>Audio · Unchecked | Slow sections | MTVU on · normal EE | [Archive](https://github.com/felipebasurto/caliza/blob/5406029505dfcf51cec41f1182e5b92697138a39/ps4/PERFORMANCE.md) <br>22c2431 |
| God of War II | Europe  | Unverified | Unchecked <br>Audio · Unchecked | VU busy 998 ms/s in slow sections | MTVU on · normal EE | [Archive](https://github.com/felipebasurto/caliza/blob/5406029505dfcf51cec41f1182e5b92697138a39/ps4/PERFORMANCE.md) <br>22c2431 |
| Grand Theft Auto: San Andreas | USA SLUS-20946 | Unverified | Unchecked <br>Audio · Unchecked | ~18 FPS reported | Unknown | [Legacy](https://github.com/felipebasurto/caliza/blob/5406029505dfcf51cec41f1182e5b92697138a39/ps4/COMPATIBILITY.md) <br>Legacy |
| Mortal Kombat: Shaolin Monks | USA SLUS-21087 | Unverified | Unchecked <br>Audio · Unchecked | 15–27 FPS reported | Unknown | [Legacy](https://github.com/felipebasurto/caliza/blob/5406029505dfcf51cec41f1182e5b92697138a39/ps4/COMPATIBILITY.md) <br>Legacy |

Community reports and historical records stay separate from the current console run. Conflicting results are retained. The loading issue on the European Hit & Run release remains open.

Tested Lab package SHA-256 · `9812fa26da9ca19ff1c3a0f3544ec4970cf1e8103c93111b562368e9e7e44190`

## Updating the tracker

Add a reviewed row to [tests.csv](tests.csv) and run `python3 generate.py` on this branch. For a PS4 Lab row, add its matching timing samples to [timings.csv](timings.csv). The generator verifies the FPS calculation and checks for gaps. Check that the selected scene matches the timing window. Keep private logs, game files, BIOS images, memory cards and save states off the public branch.
