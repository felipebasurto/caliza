# Performance evidence and measurement protocol (AI-assisted)

## Current evidence

No new console performance measurement exists tonight. Do not claim speedups yet.

Inherited README claims:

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
