# PS4 performance test 0.7.0

## What to check

Run the same disc, settings, route and time window as before. Start from Play for loading issues. Keep original logs private. [Lab](AGENT-QUICKSTART.md) checks boot progress. The companion panel's Game test summary also supports manual sessions. Compare wall time, audio and input alongside VSync/s. Color conversion commands (CSC) are a clue to workload, not proof of video playback.

| Report | Evidence and next check |
|---|---|
| [#17](https://github.com/felipebasurto/caliza/issues/17) Crash Twinsanity | Both regions boot with complete images. The reported PAL run at 1× still spent about 996 ms/s on the EE thread. Keep the existing XGKick fix. Check the same route with normal EE before testing 75%. |
| [#17](https://github.com/felipebasurto/caliza/issues/17) Hit & Run PAL | Loading stalled after sector 761867 on one setup. A different PS4 reached gameplay. Check Start separately from the street. Only after reaching gameplay, try the optional per-game Recommended preset (75% EE, mild skip, native, MTVU). Prior matched Lab captures improved from 19.36 to 34.11 VSync/s, still below 50. |
| [#18](https://github.com/felipebasurto/caliza/issues/18) Ratchet & Clank 2 | 10–25 FPS on early gameplay, little renderer difference. Keep EETiming for DMA. Check early EE/GPU load. paraLLEl-GS uses supersampling, so a change can leave display dimensions unchanged. |
| [#19](https://github.com/felipebasurto/caliza/issues/19) Siren 2 | Repeat the camera turn in the tutorial. Isolate the widescreen patch for distortion only. Keep the XGKick fix. Check movie pacing separately. |
| [#20](https://github.com/felipebasurto/caliza/issues/20) Gregory Horror Show | Strongest control for reported movie slowdown. Compare intro and tutorial separately, with audio. |
| [#21](https://github.com/felipebasurto/caliza/issues/21) Klonoa 2 | Stage one reportedly reached ~50 FPS on paraLLEl-GS vs ~23 on Vulkan. Try paraLLEl-GS first. Preserve clamp, timing and CPU CLUT fixes. Check shadows and water. |
| [#22](https://github.com/felipebasurto/caliza/issues/22) Super Monkey Ball Deluxe | Time one Challenge stage up to the goal. Compare the climb separately. Keep the EE rounding fix. |
| [#23](https://github.com/felipebasurto/caliza/issues/23) Scandal | Compare opening and first choice against menus. Preserve InstantDMA for graphics. Check audio sync. |
| [#24](https://github.com/felipebasurto/caliza/issues/24) Dawn of Mana | Separate intro playback and ~20 FPS tutorial. Check both with the same renderer. Keep the half-pixel fix. |

Reports 19–24 came from one PS4 Fat on 5.05, ISO on HDD, 1×. No per-session logs were supplied. No global clock or renderer changes are inferred from them. See the [game tracker](https://github.com/felipebasurto/caliza/tree/game-tests#readme) for prior measurements. No physical PS4 results are available for this package yet.

## Host regression check

Run `python3 ps4/tools/test_ipu_output.py`. On Apple Silicon use `IPU_X86=1` for the x86-64 SSE2 path under Rosetta. The harness compiles production command and pixel routines with synthetic inputs, stalling output and a simulated FIFO. It checks fragmented output against an uninterrupted transfer, including indexed scratch loss and color sign offsets with thresholds.

For comparison, copy this script to the same location in a v0.6.0 source snapshot. Run with `IPU_BENCH_ONLY=1 IPU_X86=1` to skip the known failing sign-offset check on the old version. In two host trials with 8-QWC transfers and 5,120 blocks per timed sample (median of seven), CSC RGB32 without dithering took 3.814 / 3.844 ms before and 1.155 / 1.147 ms after. Dithered CSC RGB16 took 3.971 / 4.072 ms before and 1.735 / 1.737 ms after. Output hashes matched across all six timed cases. The new code reuses decoded data after a partial write and keeps the sign offset inside the current RGB32 block. No timing change is made to emulated DMA. These are isolated host measurements.
