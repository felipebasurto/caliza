# Caliza compatibility matrix (AI-assisted)

> **Rebrand note (2026-11-26):** this product is now **Caliza** (repository: <https://github.com/felipebasurto/caliza>), a separate GPL-3.0-or-later product built on the PCSX2 core - no longer branded as a PCSX2 fork variant. Evidence, hashes and commit references dated before the rebrand use the old PS4SX2/PS5SX2 identity and `/data/PCSX2` paths (shown here already renamed where operational); they remain valid historical records. The data root is now `/data/caliza` and the first boot after upgrading copies the user's settings, memory cards, saves, BIOS and patches from the old folder automatically (games and texture packs are read from the old folder in place - nothing is moved or deleted). See `ps4/BRAND.md` for the identity guide.


This matrix separates inherited claims, static evidence, host verification, and console verification. Do not treat a row as proven on PS4 unless the evidence column says so.

## Compatibility candidate, 2026-12-13

The bundled database has 12,917 serials, not 12,917 verified games. Relative to `6185ede`, 76 serials were added, none removed, and 104 entries have new or changed behavior (91 existing, 13 newly recognized). This excludes title-only changes and two normalized CRC keys. The separate Orbis fan-mod alias brings the runtime lookup table to 12,918. Each external `resources/GameIndex.yaml` entry overrides its entire serial, case-insensitively. Missing serials still use the packaged database. Check the resources path in `boot.log` and the external and packaged profile counts in `emulog.txt`.

Source: selected [PCSX2 GameIndex](https://github.com/PCSX2/pcsx2/blob/cf68d519363259a07ac114a8aecb4bf9080fcd50/bin/resources/GameIndex.yaml) entries and GPL core changes for [CDVD rotation/read-ahead](https://github.com/PCSX2/pcsx2/commit/68cca1216b), [CLV transitions](https://github.com/PCSX2/pcsx2/commit/1e4f91a1c2), [VU status flags](https://github.com/PCSX2/pcsx2/commit/d015b27b91), [SPU2 keys](https://github.com/PCSX2/pcsx2/commit/cf68d51936), [Vulkan submission](https://github.com/PCSX2/pcsx2/commit/11acbbe0b3) and [target page rearrangement](https://github.com/PCSX2/pcsx2/commit/0d302beabf) with [follow-up fixes](https://github.com/PCSX2/pcsx2/commit/ae3648cb96). The page fix is a bounded adaptation for the hardware renderer, not a change to paraLLEl-GS or software rendering.

Host checks: `bash ps4/tools/run-host-tests.sh /tmp/caliza-compat-host` and `bash tests/caliza/run-all.sh`. These cover serial decoding, VU status flags, SPU2 registers, optical-drive timing, real libchdr parent recovery with generated media, and address preservation across all nonzero 6-bit framebuffer pitch pairs at both page heights. They do not exercise a PS4 GPU or certify game compatibility.

### Graphics profiles — host evidence

The VM's RapidYAML reader and the settings reader agreed on all 9,943 numeric hardware-fix values across the 12,918 runtime profiles in a host replay. This compares parsed values, not rendered pixels. A separate replay with one custom profile retained 12,916 other packaged serials before Orbis additions.

Changing a manual graphics fix on either settings surface now activates the per-game switch and saves missing database defaults in the same write. Internal fixes such as target-page rearrangement come from the local database, not the browser. Explicit player choices take precedence when re-enabling manual fixes. On console, compare Xenosaga III's scene transitions before and after changing just the half-pixel setting. Disable manual fixes to return to automatic behavior.

### Runtime tuning — host evidence

An archived Burnout 3 PAL run measured 47.5%, 52.3% and 57.0% speed at 1×, 75% EE and 75% EE with mild skipping. All three failed, but the previous tuner reapplied the last result. A host simulation fed those rates to the worker with synthetic VSync counters and a simulated CPU acknowledgement. The new worker left the game file unchanged. The same harness checked cancellation, a concurrent user edit, a failing final measurement and a successful lower-resolution result under ThreadSanitizer. These are not new console performance measurements.

Trials are temporary memory settings. The boot flag waits for game execution at normal speed; the winner needs a second full measurement before the single atomic save. Auto-boost is off by default. Automatic changes to unsynchronized GPU readbacks require opting into Auto-boost, and a manual readback preference or TimeSplitters: Future Perfect prevents that switch. Do not infer visual correctness or input response from VSync speed.

### Disc loading — host evidence

The library and the drive now use the same ISO9660 sector layout. Previously the scanner could read a Mode 1 serial at byte 16 while the drive looked at byte 24 and treated the disc as audio. The reader also counted some stored pregaps twice, rejected valid short CSO final frames and accepted incomplete ZSO output. A cancelled read could race with the next seek.

`bash tests/caliza/test_disc_io.sh` runs the production scanner, codecs, read-ahead thread, CDVD dispatcher, ISO9660 reader and ELF loader. With `chdman` installed, 26 generated cases passed, including 1,600 interrupted reads across the 25 valid images and a negative test for a truncated ZSO decode. The tests compare the ELF entry point and patch-selection CRC, guest disc type, layer break, lead-out, six sector transfer sizes and raw channel bytes. Rerun with `SANITIZE=address,undefined` and separately with `SANITIZE=thread`. The generated MIPS executable is read, not executed.

Supported here: single data tracks in ISO, BIN, IMG and flat MDF, CD/DVD CHD including sibling parents, and CSO/ZSO v1. Raw BIN/IMG/MDF library entries still require 16 MiB. Stored vs virtual CHD gaps follow [MAME's track accounting](https://github.com/mamedev/mame/blob/master/src/lib/util/cdrom.cpp). This does not add CUE/MDS parsing, multi-track audio or CHD subchannel passthrough. On console, check the same release as an uncompressed image and as CHD, including a seek-heavy scene and a save/reload. Verify a DVD9 game past its layer transition.

### Multi-disc games — host evidence

The native launch now passes the scanner's ordered set, resume image, save path and tuning request directly to boot. A playlist can sit above two separate disc folders. The backend tests use generated images with the two Xenosaga III serials, including a Windows-style playlist, a secondary-disc auto-save, a backup with no primary, a startup disc and a separate ELF launch. The VM checks the mounted serial and CRC against the resume filename before loading. The index groups states by serial, so it cannot distinguish two images sharing a serial by revision at scan time; an incompatible resume is rejected at boot.

The CDVD integration test separately switches from a generated raw Mode 1 CSO with a pending read to a dual-layer ISO, rejects an unavailable replacement, reopens the previous image, handles loss of both images and reinserts a disc. It uses the production drive transaction and a host open callback without VM block dumping. Passing this test does not verify guest tray events, state deserialization or memory-card contents.

### Priority console checks — all pending

| Release | What to verify in play |
|---|---|
| Xenosaga III `SLUS-21389`, `SLUS-21417` | Both discs, crystalline surfaces, scene transitions, disc swap and save continuity. |
| Guitar Hero Smash Hits `SLUS-21866` | Character selection, video-mode switches, audio timing and controller behavior. |
| Hitman: Blood Money `SLUS-21108`, Turok: Evolution `SLUS-20333`, Street Fighter EX3 `SLUS-20130` | Post-processing, underwater clears, screen edge artifacts. Compare hardware at 1× and 2×. |
| Ar tonelico II `SLUS-21788`, `SLES-55444` | BGM during Dual Talk; check the correct regional patch was loaded. |
| Flame of Recca `SLPM-65605` | CRC `9BDBA170` only: verify movie playback no longer stalls. |
| Maze Action `SLES-51863`, NBA Street Vol. 2 `SLPS-25239` | Character geometry and environment visibility respectively. |
| Gran Turismo 3 `SCES-50294`, Gran Turismo 4 `SCUS-97328` | Opening sequence, shadows, lens flare and inherited fixes when enabling manual settings. |

Use the [console QA procedure](CONSOLE-QA.md). Keep a record per disc and game revision. A matching executable with advancing frames is boot evidence, not a completed playthrough.

## Game-level matrix

| Title | Serial | Status | Evidence | Settings/notes |
|---|---|---|---|---|
| Crash Twinsanity | SLES-52568, SLUS-20909 | Both boot with complete images. Slow audio and video reported. | [#17](https://github.com/felipebasurto/caliza/issues/17), v0.6.0 on PS4 Slim, USA v2.00 log | Hardware 3×, normal CPU, MTVU on. Retest both regions. |
| The Simpsons: Hit & Run | SLES-51897 | Loading screen reported at the main menu. Cause unknown. | [#17](https://github.com/felipebasurto/caliza/issues/17), v0.6.0 on PS4 Slim | Hardware 3×, normal CPU, MTVU on. Verify entry into gameplay from a cold boot. |
| Grand Theft Auto: San Andreas | SLUS-20946 | Inherited claim: runs; menus/cutscenes full speed; gameplay ~50%/~18 fps | README only; not retested tonight | CPU-limited on base PS4; widescreen patch claimed working |
| Mortal Kombat: Shaolin Monks | SLUS-21087 | Inherited claim: runs; 15-27 fps heavy scenes | README only; not retested tonight | GS renderer CPU work limited |

### Retesting report #17

The reporter traced the original PAL boot failure to an incomplete ISO. The scanner now warns when both copies of the ISO 9660 volume length agree and exceed the available sectors. A trimmed image can still be launched from Details. This check cannot detect corruption within a full-length image. For an original unmodified Simpsons PAL ISO, the bundled [disc database](../bin/resources/RedumpDatabase.yaml) lists 1,650,065,408 bytes and MD5 `120303830f950cd456c3c8f034550991`.

- **Crash** — The USA capture averaged 69.9% emulation speed across 190 running intervals including startup. VIF1 handled 40.7% of whole UNPACK packets directly between counter samples. The log lacks individual packet keys. Compare `packed_upk`, speed and audio on the same route with identical settings against v0.6.0. The host test alternates four colliding formats and measures cache hits only.
- **Simpsons** — From t+121s to t+138s the EE and IOP counters advanced before the player paused. The capture has no disc trace. Start without resuming, note when loading begins and keep the game running for at least 60 seconds there. Run `python3 ps4/tools/analyze_run.py <log-directory>` on a fresh capture. Each `[cdvd]` line covers one emulated second. Check completed sectors, exhausted retries, out-of-range requests and sustained DMA waits. An idle drive alone does not establish a hang. Repeat with MTVU off as a separate control.

## Component matrix

| Component | State | Evidence/verification | Risk/notes |
|---|---|---|---|
| Build compile/link/package | Verified host/container | 584 objects; ELF, eboot, PKG produced; final candidate evidence in `ps4/STATUS.md` | Not console-run |
| Dynamic imports | Statically audited | Current candidate: 257 dynamic imports, 0 unresolved, no known PS5-only imports | Runtime module behavior still needs console validation |
| Executable memory/JIT | Inherited evidence + static design | README games imply recompiler runs; Memory.cpp uses executable direct memory by default | Must be console-verified per firmware/loader; executable-memory probe failure now selects interpreter fallbacks rather than pretending recompilers are usable |
| Vulkan renderer/RADV | Implemented; not console-verified tonight | RADV statically linked; `radv_GetInstanceProcAddr` present in ELF; WSI shim documented | Runtime feature/synchronization health needs console logs |
| Software renderer fallback | Compiled and selectable | SW renderer objects in Makefile; renderer selection logic present | Very slow on Jaguar; correctness oracle only |
| Threading/MTVU | Implemented; MTVU default on for PS4 | Prior branch work; no runtime verification tonight | GameDB can still disable MTVU per game |
| Input | Implemented | host pad remapping tests pass; DS4 path inherited | Disconnect/hotplug handling improved; PS4 connected-byte layout remains console-unverified |
| Audio | Implemented + telemetry | `[audio]` underrun/output-error counters added | Runtime latency and user ID behavior unverified on PS4 |
| BIOS detection/loading | Implemented | `/data/caliza/bios`; embedded personal BIOS copy path exists | Redistributable PKG must remain BIOS-free |
| ISO loading | Implemented + failure-path hardened | `/data/caliza/games`, USB scanning inherited; truncated/corrupt reads now propagate errors, partial async reads fail, and retry exhaustion completes with a CDVD error instead of wedging | plain NFSv3 shares are exposed through `/net/shareN`; console scan/load/error recovery behavior unverified |
| Memory cards | Implemented + failure-path hardened | file/folder cards now bound out-of-range writes, retain dirty pages after host write failure, close metadata atomically, and expose storage failures to log analysis | Needs real console persistence, power-loss, and corruption-recovery tests |
| Save states | Implemented + hostile-input hardened, console-unverified | load path streams entries; fixed memory truncation, oversized vectors/strings, GIF queue geometry, HostFS handle counts, and USB/OHCI/control state are validated | Legitimate-state save/load compatibility and flexible-memory headroom need console validation |
| Frontend/shelf | Implemented through Vulkan WSI | fe_ps5 Vulkan shelf | CPU overlay VideoOut buffers API is PS5-only/stubbed |
| Cover downloads | Implemented, console-unverified | Uses the mbedTLS HTTPS client with Mozilla roots; HTTP/SSL system library dependencies removed | Test online, offline, DNS failure, redirect, and certificate failure on console |
| PS4 Pro mode | Enabled in package SFO | attribute `0x00810000`; Neo mode default 2x upscale | Not measured on Pro |
| Smart Tune | Experimental, host-tested | CPU thread applies in-memory trials and checks effective settings. Failed runs do not replace the game file. | Verify `[smarttune]` results during active gameplay. A running ELF can still be at a title screen. |

## Required console smoke protocol

When a console is available, run exactly this sequence and preserve `/data/caliza/boot.log`, `emulog.txt`, `settings.log`:

0. Install only the candidate whose current expected PKG SHA-256 is recorded in `ps4/STATUS.md`; verify that hash before installation.
1. Cold boot to shelf.
2. Confirm BIOS detection without any BIOS in PKG.
3. Start a legally owned test ISO at native resolution.
4. Record 60 seconds with default settings.
5. Toggle MTVU off/on only after restart and compare.
6. Test hardware renderer and software renderer on the same scene.
7. Disconnect/reconnect player 1 controller while input is held.
8. Save and load state slot 1.
9. Return to shelf and confirm memory-card/NVRAM flush.
10. Record GPU/audio/input/network lines: `[ps4wsi]`, `[audio]`, `[pad]`, `[covers]`, `[https]`, `[vkwait]`, `[threads]`, `[vsslow]`, `[copies]`, `[readbacks]`.
11. Optional USB input test: create empty `/data/caliza/flags/usbkbm`, restart, connect a USB keyboard/mouse, and preserve `[kbm]` lines. Remove the flag if module loading or input misbehaves.
