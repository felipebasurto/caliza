# Performance evidence and measurement protocol (AI-assisted)

## Current evidence

No controlled before/after console measurement is available for these changes. The old PS4
captures below identify workloads; host timings do not measure gameplay FPS.

### Gameplay: VU1, GIF and EE

Archived PS4 runs from `22c2431`, not the optimized build, with MTVU enabled, EE cycle rate/skip
at 0 and the default 2 MiB lap:

- **God of War II (Europe):** median VU busy 998 ms/s, 6,874 ring stalls/s and 128 ms/s
  of EE ring waits in slow samples. Mean measured GPU busy was 373 ms/s. The optimized path
  targets the producer/consumer handoff without changing the emulated clock or graphics settings.
- **Burnout 3: Takedown (Europe):** median VU busy 0 ms/s and GS idle 920 ms/s in slow samples.
  Isolated vsync queue spikes (max 458 ms) previously caused a misleading GPU diagnosis. Check
  the EE path here, not the MTVU throughput result. Identify captures by `[boot] game:`, not folder name.

Run `bash ps4/tools/run-host-tests.sh /tmp/caliza-gameplay-tests` and then
`/tmp/caliza-gameplay-tests/test_mtvu_transport --bench`. The benchmark compares the old
Boost ring plus batched shared byte counter against the production PATH1 queue. It generates
descriptor traffic, not recorded game instructions. The two-thread test models the XGKICK
credit handoff; it excludes GIF data processing, kernel sleep/wake, GPU work and presentation.
On Apple Silicon, five benchmark processes after conservative 64 KiB byte-retirement batching,
median of per-process speedups:

| Transport shape | Legacy to current |
| --- | ---: |
| One thread, 1-packet control | 1.10× |
| One thread, 64-packet control | 1.13× |
| One thread, 1024-packet control | 1.31× |
| Two-thread XGKICK handoff | 22.05× |

The earlier exact-byte-retirement queue regressed the one-thread 64-packet control to about
0.65×. Batched byte publication, exact descriptor retirement and cache-line separation removed
that regression; the queue still runs between two threads on console. At descriptor exhaustion
the producer briefly spins, then sleeps to let a lower-priority consumer run, following the
existing runtime and
[ps4-kit scheduling notes](https://github.com/iHaiDeeZ/ps4-kit/blob/main/docs/merge-notes/runtime-core.md).
Descriptor allocations fall from three 1 MiB arrays to one
768 KiB array at the same PATH1 capacity; this is not an RSS measurement. Whole VIF1 UNPACK
headers shrink from 64 to 32 bytes, excluding unchanged payload and lookahead. The PS4 non-LTO
link also inlines the live JIT eligibility read (1,058 direct call sites previously).

The Burnout 3 pipeline-cache size replay starts at 36,086,504 bytes. Two periodic writes of
36,093,704 and 36,109,928 bytes become one of 36,109,928. Warm-cache growth below 1/128 is
deferred at most one extra 1,500-vsync interval. VM stop and renderer close force a flush.
An abrupt termination in the extra interval can require recompiling recent shaders next boot.
This reduces write traffic, not the final cache file size.

For hardware validation compare `6185ede` and the candidate on the **same** game, scene, cache
warmth, renderer, and console following the protocol below.
Run `python3 ps4/tools/analyze_run.py <capture-directory>` on each log.
Check `packed_upk` (cumulative direct hits/whole packets),
ring stalls, speed, audio errors and frame pacing. Check save/load, return to library, long
sessions wrapping the descriptor and byte counters, and `flags/vifslow` for the generic UNPACK
fallback. The flag changes other VIF paths too, so it is not a substitute for the baseline build.

### Library host replay

Run `BASELINE=6185ede RUNS=5 bash tests/caliza/bench_library.sh` from the repository root.
The runner compiles that revision from a temporary Git archive and the working sources at `-O2`,
then alternates baseline and current runs. Omit `BASELINE` for current only. `GAMES` and
`SCAN_GAMES` change the two fixture sizes. Timings exclude compilation and fixture creation.

Apple Silicon, Apple Clang 21, five runs per variant. Wall time in ms, median [min–max];
speedup is the ratio of medians. The wide ranges make these unsuitable as CI thresholds.

| Workload | 6185ede | Optimized | Speedup |
| --- | ---: | ---: | ---: |
| Library idle, 60 frames | 2695.66 [2586–5502] | 6.15 [4.66–13.62] | 438× |
| Library scroll, 60 frames | 3121.99 [2582–5025] | 6.53 [5.06–14.47] | 478× |
| Disc selectors, 60 frames | 110.42 [81–189] | 0.685 [0.52–1.38] | 161× |
| First scan with cover discovery | 521.02 [504–1202] | 10.05 [8.78–18.91] | 52× |
| Rescan | 533.72 [506–928] | 7.61 [7.54–16.43] | 70× |

The model replay uses 4,096 titles sampled from the bundled PCSX2 GameIndex, generated paths
and metadata, and four forced snapshot deliveries per 60 frames. It times input and view construction,
not backend generation, graphics, presentation or emulation. Median scrolling CPU time fell from
3,027.58 to 6.52 ms; median peak process RSS for the idle + scroll replay fell from 14,352 to
11,136 KiB. The separate two-selector process went from 8,736 to 6,256 KiB. RSS includes fixtures
and allocator overhead; it is not console RAM usage.

The scan uses the production storage worker, 1,000 temporary file entries, 250 mixed-case sidecar
covers and 750 recent 404 markers. An inspector supplies known serials; this excludes image decoding,
serial extraction and USB/NFS latency. Both variants found all 250 covers. The subsequent automatic
queue went from 750 candidates to zero; this counts suppressed requests, not network bytes or
disk-space savings. Explicit retries still bypass the marker. Queue planning is outside scan timing.

`bash tests/caliza/run-all.sh` checks bounded tile and option counts, same-revision focus restoration,
unchanged polls, cover retries, and identical draw vertices and texture bindings for full and windowed
grid, fan and list views at three text scales. On hardware use `CALIZA_ESTRATOS_PERF=1` or the
`/data/caliza/flags/estratos_perf` flag to compare tick, scene and presentation independently.

### Inherited README claims

- GTA San Andreas: gameplay around 50% speed / ~18 fps on base PS4;
- Mortal Kombat Shaolin Monks: around 15-27 fps in heavier scenes.

These are compatibility/reference claims only, not controlled benchmarks.

## Measurement protocol

For every candidate compare the same commit baseline, same game/scene, same settings, same console model, after warmup:

1. boot to shelf, start title;
2. load the same savestate or stand in the same scene;
3. collect 60 seconds after 10 seconds warmup;
4. record internal speed/FPS if available and all telemetry lines;
5. repeat 3 runs; report median and range;
6. capture CPU affinity/settings and upscale/renderer/MTVU state.

Metrics:

- internal emulation speed/FPS;
- frame time mean/p95/p99 if available;
- `[vkwait]` wait time per second;
- `[vsslow]` presentation backlog;
- `[threads]` CPU/thread distribution;
- `[copies]`, `[readbacks]`, `[shaders]` time;
- `[ps4wsi]` flip fallbacks/acquire timeouts/register retries;
- `[audio]` underrun grains/output errors;
- RSS/flexible/direct memory if measurable;
- boot-to-first-frame time.


## Experimental paraLLEl-GS flags

These flags are A/B switches only. They are off by default and are not performance claims until the same scene is measured on real PS4 hardware:

- `/data/caliza/flags/pgsmsaa`: enables MSAA-like fast shading for fully covered super-sampled sample groups. Texture/color evaluation is shared inside the pixel group, so the result is intentionally not bit-exact. Z, edges and blending still use the super-sampled pipeline.
- `/data/caliza/flags/pgstilewide`: widens paraLLEl-GS coarse binning tiles by one power of two. This should reduce binning list work but makes shading tiles scan more primitives; it is exact in principle, but the performance tradeoff is scene-dependent.
- `/data/caliza/flags/mtvu4m`: uses a 4096 KiB MTVU lap instead of the default 2048 KiB. This only adds buffering; if VU1 execution is already saturated, it is expected to move or delay stalls rather than create new throughput.

## Instrumentation now available

- `[ps4wsi]`: noteworthy present/acquire/VideoOut registration deltas.
- `[audio]`: transitions into underrun-refill state, plus `sceAudioOutOutput` failures.
- Existing `[copies]`, `[readbacks]`, `[shaders]`, `[threads]`, `[vkwait]` lines remain the primary performance evidence.

## Safe performance hypotheses to test later

1. Measure EE thread breakdown before considering an IOP thread.
2. Validate the 2048 KiB PS4 MTVU ring on hardware using MTVU counters. The backing store now also allows an experimental 4096 KiB lap (`/data/caliza/flags/mtvu4m` or `EmuCore/Speedhacks/OrbisMTVURingKB=4096`); compare ring stalls, `vu_busy` and end-to-end speed in the same scene before changing the default.
3. Measure spin vs sleep behavior by scene; do not assume spinning is always better.
4. Measure base PS4 native vs Pro 2x defaults separately.
5. Measure shader pipeline compile hitches from `[shaders]` before considering VU/pipeline caching.
6. Reduce CPU-side GPU copies/readbacks only after `[copies]`/`[readbacks]` evidence identifies the dominant kind.

## Static-memory reduction checkpoint

The current normal candidate has reduced ELF `.bss` from the original 99,733,824-byte reference to about 26.5 MiB. The largest single step caps the PS4 MTVU backing at 4096 KiB instead of keeping the upstream 16 MiB maximum resident. Default PS4 behavior is unchanged because the logical ring still defaults to 2048 KiB; values through 4096 KiB remain available as an experiment. This is a deliberate memory-pressure tradeoff and needs proper hardware testing.

## ThinLTO experiment checkpoint (2026-11-26)

`LTO=1` now configures and packages successfully after using the LLVM 21 linker matching clang-21 and disabling RELRO segmentation for the PS4's one-RW-load packaging constraint. Experimental package: `/Users/felipe/ps4-build-work/ps4sx2-candidate-lto1-experimental.pkg`, SHA-256 `5001507188009b9cbfe7ca9db04ec6f2cd96b9c6579d69f139da3efceafbd4d2`, 60,424,192 bytes; 251 dynamic imports, zero unresolved, zero known PS5-only imports. This is only a build-validated experiment: no boot, compatibility, or performance claim exists until hardware A/B measurement.
