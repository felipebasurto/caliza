# Changelog

All notable changes to Caliza are documented in this file.

Caliza is free software under the GNU General Public License, version 3 or later (`COPYING.GPLv3`), based on modified PCSX2 code. Caliza does not include BIOS files, firmware, decryption keys, or games.

## Unreleased · PS4 testing needed

- **EE recompiler, round 3.** Long sequences of integer arithmetic can now use up to 12 CPU registers. Caliza also avoids saving temporary values that the game immediately replaces and simplifies some masked shifts. Several synthetic workloads ran faster on the host. A few mixed workloads showed small slowdowns. [Test results and limits](ps4/EE-CODEGEN.md) are available. Gameplay speed on PS4 remains unverified.

- **EE recompiler, round 2.** Caliza reuses register analysis when compiling PS2 code and shares recovery code between compatible blocks. This saves space in the code cache and reduced compilation time on longer host test blocks. Gameplay speed still needs testing on PS4. The revised test also found that the earlier 68.5% synthetic execution gain did not reproduce consistently with full register analysis. See the [round 2 measurements](ps4/EE-CODEGEN.md).
- **IOP correctness.** Byte and halfword writes now pass only the requested bits to memory handlers.

- **PS2 CPU performance.** Extended the fast block integrity check down to short 4–28 byte blocks with cold discard stubs (removing hot argument setup on every entry) and made `rsi` available as a 9th general-purpose EE register when fastmem is enabled, reducing register spills and code size on register-heavy blocks. In independent host benchmarks and AMD Jaguar (`btver2`) pipeline simulations against `7c0632a`, small-block checks took 20.4% less time (−31.9% to −45.5% modeled Jaguar cycles, −36.9% hot bytes) and a 9-live-register EE loop dropped 68.5% (−39.1% modeled Jaguar cycles, −45.3% hot bytes) with bit-exact interpreter equivalence. Real PS4 gameplay speed is still unmeasured. See the [EE test method and results](ps4/EE-CODEGEN.md).
- Caliza also checks up to four instructions at once before reusing compiled code (32–512 byte blocks). This check took 32–35% less time in a local test with 256 blocks sampled from Rumble Racing. Gameplay speed on PS4 is still unknown.
- The EE recompiler also generates shorter code for arithmetic, addresses, jumps and division by constants. Fixed incorrect remainders for some signed divisions.
- **News.** Press △ in Diagnostics for a summary on the TV. Scan the QR code or choose News in the companion panel for details. The panel can check GitHub for new releases and previews when opened. This is off by default and never uploads your game list or reports.
- Fixed an intermittent hang when closing an idle library.

To compare performance, use the same save, scene, settings and amount of play time. Include any change in audio, controls or loading in your game report. Back up saves before installing a preview.

## [0.7.0-test.2](https://github.com/felipebasurto/caliza/releases/tag/v0.7.0-test.2) · 2026-12-18

- One ZIP contains the PS4 package, computer tool and instructions. In the companion panel choose **Diagnostics → Test my library → Copy instructions** to get started. Confirm the matching six digits on the TV.
- Review the local report before sharing. Startup checks can miss gameplay problems, including menus that animate while loading is stuck.

## [0.7.0-test.1](https://github.com/felipebasurto/caliza/releases/tag/v0.7.0-test.1) · 2026-12-18

- Combined play and automated library testing in one PS4 app. Added a game summary and optional recommended settings for the European releases of Hit & Run and Underground 2.
- Reduced repeated work during video conversion, fixed a write past the RGB block and added warnings for incomplete disc images.

## [0.6.0] - 2026-12-13

> Alpha build tested on host only; on-console PS4 validation is still pending. Host transport, disc-image and input-packet measurements are not gameplay claims.

### Emulation performance and correctness

- Reworked the MTVU PATH1 transport into one 768 KiB single-producer/single-consumer queue, reduced VIF1 UNPACK command headers from 64 to 32 bytes, and fixed the ARM64 batch-64 regression with conservative 64 KiB byte-retirement batching. The synthetic host transport medians are 1.10×, 1.13×, 1.31× and 22.05× for the two-thread handoff; these are not frame-rate measurements.
- Added or refined EE/VU dispatch, event handling, JIT eligibility, Vulkan pipeline-cache checkpointing, paraLLEl-GS cache/context behavior, diagnostics and renderer synchronization paths.
- Corrected selected CDVD timing, SPU2 register/key handling, VU status flags and Vulkan synchronization behavior, and added bounded target-page rearrangement for 36 exact game releases.

### Compatibility database and settings

- Expanded the bundled database to 12,917 serials, with 76 added serials and 104 new or changed behavioral profiles relative to `6185ede`; one Orbis-specific alias brings the runtime lookup table to 12,918.
- External `resources/GameIndex.yaml` entries now override complete serial entries consistently, while missing entries continue to use the packaged database. Manual graphics overrides preserve unrelated title-specific fixes.
- Host replay verified agreement on all 9,943 numeric hardware-fix values between the VM and settings readers. This validates parsing, not rendered output.

### Disc loading and multi-disc continuity

- Unified scanner and drive disc-layout handling, corrected Mode 1/Mode 2 data offsets, CHD pregap accounting, cooked/raw CD reconstruction, CSO/ZSO final frames, DVD9 metadata and decompressor cancellation synchronization.
- Host tests passed 26 generated production-reader scenarios, including 1,600 interrupted reads and sanitizer runs. Multi-track CUE/MDS and CHD subchannel passthrough remain unsupported.
- Multi-disc playlists now survive the native shell-to-VM handoff across folders, and resuming an auto-save made on a secondary disc selects that disc before loading the state.

### Input and pause menu

- Corrected DualShock 2 pressure scaling, modifier defaults, analog-mode retriggering, motor strength ordering, squared-radius directional deadzones and guitar whammy scaling.
- Added player-one specialty controller selection for DualShock 2, Guitar, Jogcon, neGcon and Pop'n through the settings backend and companion panel; DualShock 2 remains the default.
- Players 2–4 are now isolated while the pause menu is captured and remain neutral after closing until their buttons and triggers are released. Real hotplug and multitap behavior still require console validation.

### Library, scanning and Smart Tune

- Added revision-aware catalog snapshots, cached sorting, bounded UI windows, batched cover discovery and negative cover-request caching. Host library medians improved substantially, but these measurements do not describe emulation performance.
- Smart Tune trials now run in memory, require a second passing measurement before saving, reject invalid boot/fast-forward samples and preserve concurrent user edits. Failed measurements such as the archived Burnout 3 run no longer overwrite working settings.

## [0.5.0] - 2026-11-29

> Alpha build tested on host only; on-console PS4 testing is pending.

- Expanded the pause menu into an in-game hub with a 10-slot save-state gallery, screenshot previews, slot locking, quick settings, smart auto-save, fast forward and restart.
- Fixed migration publication on consoles without `link(2)`, renderer cache/fence/render-pass issues, dense-frame vertex-buffer growth, library scanning and cover restart behavior, per-game Auto-Boost layering, and several Estratos/web panel synchronization problems.
- Existing installations upgrade in place while preserving `/data/caliza/`.

## [0.4.0] - 2026-11-27

> Alpha build tested on host only; on-console PS4 testing is pending.

### In-game pause menu

- **Native pause menu overlay (#13):** Pause a running session at any time without exiting. Inside the pause menu, move with the D-pad or left stick to resume play, save or load across **10 save slots** (pick a slot with Left/Right or L1/R1, with automatic backup fallback on load), swap discs in multi-disc titles, or return to the library (with Cancel selected first to prevent accidental exits). Controller input stays isolated from the running title while the menu is open.
- **How to open it and first-launch trigger choice (#13):** Press and release **L3 + R3** on their own to open or close the pause menu (`L3 + R3 + D-pad` quick-save, quick-load, and disc-swap shortcuts still work while held). On first launch—or when upgrading from an older Share/Create binding—Caliza prompts you to pick one of six trigger presets (`L3 + R3`, `Touchpad click`, `L3 + R3 + L1`, `Hold Touchpad (0.5 s)`, `L1 + R1 + Touchpad`, or `Hold Options (0.5 s)`), with `L3 + R3` pre-selected. You can change your choice anytime in **Controls** or the companion web panel.
- **No clash with GoldHEN's Share menu (#13):** All six pause triggers avoid Share/Create (used by GoldHEN's cheat menu and the PS4 Share menu) and the PS button.
- **Touchpad = PS2 Select warning (#13):** Because Touchpad acts as PS2 Select, choosing `Touchpad click` warns that PS2 Select must be mapped to another button for titles that use it, and offers a one-step option to map R3 to Select.

### Interface and library

- **Modern controls category per title (#12):** When a title's `patches/` or `cheats/` folder contains a modern-controls patch or cheat group, Caliza displays it under its own **Modern controls** category (off by default) in both Estratos and the companion web panel instead of mixing it in with other patches or cheats. Titles without such a patch do not show the category. Caliza does not bundle or download these patches; `boot.log` records whether a matching patch was applied, available but off, or absent on launch.

## [0.3.0] - 2026-11-27

> Host-tested build; on-console PS4 testing is pending.

### Performance and stability

- **Jaguar scheduling, fastmem hardening, and UI frame times (#7):** Enabled Jaguar-aware CPU core pinning by default so EE, VU1, GS, and background helper threads avoid contending on the same cores. Added MTVU wait backoff, fastmem reservation and `mprotect` hardening, faster EE self-modifying-code checks, per-game VU clamp override wiring, sequential CHD read buffering, hot-loop logging cleanup, and Estratos rendering optimizations.
- **CPU, VIF, and MTVU fast paths with diagnostics and off-switches (#9):** Enabled the x86 SSE/AVX VIF unpack recompiler at runtime when code memory is executable, removed redundant COP0 event checks, reduced VIF1 dispatch overhead, and skipped redundant VU1 microprogram clears. Added startup status lines and periodic counters in `/data/caliza/logs/boot.log`, with per-feature off-switch files under `/data/caliza/flags/` (including `novifrec`, `nopin`, `noeeevent`, `novif1fast`, and `nompgskip`) so any optimization can be disabled individually without rebuilding.
- **Accuracy-preserving CPU, VU1, GS, and I/O optimizations (#10):** Adopted ten accuracy-preserving optimizations and stability fixes: branchless `LZCNT` for `recPLZCW`, constant-address `recVTLB` stack-traffic reduction, per-block VU1 memory-base register caching, 3-operand AVX FMAC emission in microVU, skipping unused 64-bit CLUT expansion, single-pass vertex-trace deduplication for Gouraud triangle strips, `GetThreadId` cache invalidation on VM reset and save-state load, GS reset/surface safety guards, upstream CPU/VU/FPU edge-case fixes (`LWR`, `SQRT.S`/`RSQRT.S`, `CTC2`, `FBRST`), and USB OHCI / DEV9 ICMP hang guards. Every change logs its status in `boot.log` and can be turned off via `/data/caliza/flags/` (`noplzcw`, `rec_vtlb_pushpop`, `novumemreg`, `novu3op`, `noclutskip`, `nogsvtonce`, `notidreset`, `nogsresetflush`, `noswextbufguard`, `nomipinv`, `noupstreamcpufixes`, `noiohangguard`).

### Interface and library

- **Per-patch and per-cheat toggles in Estratos (#8):** Per-game settings now show individual on/off toggles for each downloaded patch and cheat group directly in Estratos, staying in sync with the companion web panel and automatically keeping cheat support enabled when a cheat is toggled.
- **Patches and cheats folder fix (#8):** Fixed downloaded patch and cheat files being written into `/data/caliza/` instead of `/data/caliza/patches/` and `/data/caliza/cheats/`, with automatic relocation of previously misplaced files when unambiguous.
- **Simpler default FPS counter (#6):** The default on-screen Info box now displays a clean, outlined FPS number in the top-right corner without a background box. The detailed EE/GS/VU load and resolution readout remains available under **FPS + load**.
- **Cover art display and download diagnostics (#11):** Fixed covers never appearing in the library. Catalog scans now resolve each game's cover path (manual, beside-disc, USB `covers/`, download cache, and OPL `ART`), and Estratos now decodes and displays real cover files before falling back to procedural placeholders. Added per-fetch lines and a scan-end summary (`found`, `downloaded`, `failed`, `missing`) to `boot.log`.

## [0.2.0] - 2026-11-27

- First public release under the Caliza name with the Estratos 2D Vulkan interface, `/data/caliza/` storage layout with resumable first-run migration, 112 global and per-game settings, memory card and save-state management, accessibility controls, and LAN HTTPS companion web panel.
- Added startup hardening for malformed library folders and async-signal-safe crash logging.

## [0.1.0] - 2026-11-26

- Initial pre-release PS4 package with OpenOrbis build, dynamic import auditing, BIOS-free package validation, and first-run data migration.
