# Caliza development handoff

Last updated: 2026-12-13 UTC
Baseline commit: `6185ededf64a`
Target: PS4 only (base and Pro)

## Evidence boundary

`PS4_HOST` is not configured in this environment. Every result below is host-side evidence unless explicitly marked otherwise. Compilation, serial-response fixtures and host concurrency tests are not proof of correct input, graphics, audio, saves or sustained gameplay on a console. The ScePad connected-byte offset, real controller hotplug behavior, multiplayer routing, live pad-type reconnection and pause-menu isolation still require the QA procedure in `ps4/CONSOLE-QA.md` on authorized hardware.

This ledger tracks the work integrated for the v0.6.0 release. Publication and host validation are not hardware evidence; keep the evidence boundary explicit in future changes.

## Verification commands

Fast host verification:

```sh
bash tests/caliza/run-all.sh
python3 tests/caliza/audit_feature_parity.py
python3 ps4/tools/audit_brand.py
git diff --check
```

Port host verification:

```sh
bash ps4/tools/run-host-tests.sh /tmp/caliza-compat-host
```

Focused sanitizer verification used for the pad protocol harness:

```sh
# Build ps4/tests/test_pad_protocol.cpp with the same sources as
# ps4/tools/run-host-tests.sh, adding the desired -fsanitize mode.
```

Timing-sensitive host runs must not share the machine with heavy concurrent builds.

## Current verification status

| Evidence | Status | Notes |
| --- | --- | --- |
| `git diff --check` | PASS | 2026-12-13 |
| `bash tests/caliza/run-all.sh` | PASS | Includes schema/backend, native model, storage, web smoke/nonblocking and brand audits |
| focused `test_pad_map` after pause-capture/dead-zone changes | PASS | Host C++ fixture |
| `bash ps4/tools/run-host-tests.sh /tmp/caliza-compat-host` | PASS | Full port host suite, including `test_pad_map` and `test_pad_protocol` |
| pad protocol ASan+UBSan | PASS | Focused host binary, including specialty pads and concurrent packet transactions |
| pad protocol TSan | PASS | Focused host binary, including concurrent packet transactions |
| `python3 tests/caliza/audit_feature_parity.py` | PASS | 2026-12-13 |
| `python3 ps4/tools/audit_brand.py` | PASS | 2,873 files scanned, zero retired-brand references |
| PS4 compile/link/import validation | PASS | 43 MiB eboot, 266 dynamic imports, zero unresolved, zero known PS5-only imports, valid OELF segments; not hardware evidence |
| `test_mtvu_transport` ASan+UBSan | PASS | Focused host binary, including batched-publication and concurrent publication checks |
| `test_mtvu_transport` TSan | PASS | Focused host binary, including concurrent producer/consumer publication checks |
| `test_mtvu_transport --bench` | PASS | Five-process medians after batched byte retirement: 1.10x batch-1, 1.13x batch-64, 1.31x batch-1024, 22.05x two-thread versus the legacy three-ring control; storage remains 3,145,728 -> 786,432 bytes. Synthetic host transport evidence, not gameplay evidence. |
| physical PS4 input or gameplay validation | NOT PERFORMED | `PS4_HOST` unset |

## Preserved completed work

These are pre-existing worktree results to preserve, not new hardware claims:

- Library/storage: revision-aware snapshots, cached sorting, bounded UI windows, batched cover discovery and negative request caching. Archived host medians: 540x idle, 482x scrolling, 153x disc selection, 51x initial scan, 57x rescan. These are library benchmarks only.
- Emulation transport: one 768 KiB SPSC MTVU path queue replacing three descriptor rings, smaller unpack headers, VU/EE/JIT/Vulkan checkpoint optimizations. The ARM64 single-thread batch-64 regression has now been investigated and corrected with conservative batched byte retirement; see the findings ledger. Earlier host transport evidence was 11.05x ARM64 and 2.02x Rosetta x86 in the two-thread transport harness before this refinement.
- Game database/runtime: 12,917 serials, added serials/profiles, alias handling, external-database override behavior and host replay agreement for numeric graphics fixes. Do not replace the bundled database blindly with upstream.
- Disc loading: shared disc identity/layout code, corrected CD sector offsets, CHD/CSO/ZSO/DVD9 handling, cancellation synchronization and multi-image continuity. Full multi-track CUE/MDS and CHD subchannel support are still not claimed. Same-serial/different-CRC autosave separation remains limited.
- Smart Tune: in-memory trials, confirmation before saving, invalid-state rejection, user-edit preservation and archived Burnout 3 failed-result regression coverage. Smart Tune is not evidence of playability.
- Input: prior real-packet protocol work fixed repeated pressure scaling, modifier defaults, analog retriggering, motor order, squared-radius stick deadzones, guitar whammy behavior and packet-boundary sample publication.

## MTVU PATH1 transport notes

- `MTVUPathQueue` remains single-producer/single-consumer: VU1 pushes descriptors and MTGS pops them after `GSgifTransfer`. Descriptor retirement is exact; byte retirement is conservative while MTGS is actively draining.
- Byte retirement is published at 64 KiB boundaries or explicitly through `MTVUPathQueue::Flush()`. A stale byte watermark only overestimates PATH1 occupancy, so it cannot authorize overwriting data still being consumed. The PATH1 buffer is 9 MiB, making one 64 KiB batch a small granularity.
- The consumer must flush before sleeping for more XGKICK work and when the MTGS ring transitions to empty. The initial implementation without the test-side flush deadlock-check hung the focused producer/consumer fixture; the fixture now models that contract explicitly.
- `PendingBytes()` is a published watermark, not necessarily exact while packets are being consumed. It becomes exact after `Flush()`. `PendingPackets()` remains exact because descriptor retirement is not batched.
- The host batch-64 regression in the exact-byte queue was an artifact of paying two release stores for every pop even when the legacy design amortized byte-return atomics. Packing both values into one 64-bit atomic fixed single-thread cost but repeatedly measured worse in the representative two-thread handoff on this ARM64 host, so it was rejected.

## Input architecture notes

- `ps4/include/CalizaPadInput.h` stores one coherent latest sample per unified PCSX2 pad index. The physical polling thread publishes through each peripheral's generic binding table; SIO consumes at `PadBase::SoftReset`, before packet bytes are shifted.
- The publisher and consumer are mutex-protected for sample publication. The consumer-side deduplication state assumes the emulator's SIO consumers are on the emulation thread; the host concurrency test proves packet atomicity under a producer/consumer race, not multiple independent consumer threads.
- The DualShock 2 Analog/System input is edge-triggered and persistent, so short press/release edges are counted across physical samples. Ordinary buttons, triggers and sticks are instantaneous state. A press that is both pressed and released before the next guest-visible packet can therefore be overwritten by the release. This is intentional latest-state behavior, not a newly introduced race; latching every momentary button would make released buttons visible after release and can change game behavior. Remaining risk: extremely short taps during severe slowdown can still be missed, as they can on polling-based controller hardware.
- Input recreation is generation-based. Replaced pad objects are retired rather than deleted because a transaction may hold a raw pad pointer; recreation is rare and bounded by user reconfiguration count. A generation refresh republishes held physical input to the new emulated pad.
- Physical polling is approximately every 4 ms. Known player handles are retried when initially absent. Disconnects publish neutral input so buttons do not stick. Users/controllers are only enumerated at game start; a newly logged-in user after boot is not dynamically assigned to a multitap slot.
- Multitap unified slots are: 0/1 main ports 1/2, 2-4 port-1 multitap slots B-D, and 5-7 port-2 multitap slots B-D. With multitap off, player 2 uses unified slot 1. With port-1 multitap, physical players 2-4 map to 2/3/4. With port-2 multitap, they map to 1/5/6.
- Multitap slot types are currently forced to DualShock 2 in the boot layer. Only player 1's main port exposes specialty controller selection.
- Keyboard/mouse input is merged into player 1 before pause-menu capture, so it follows the player-1 isolation path.

## Findings ledger

| Symptom / scope | Root cause | Code location and fix | Reproduction / regression test | Measured impact | Remaining risk / hardware status |
| --- | --- | --- | --- | --- | --- |
| PATH1 transport: exact per-packet byte retirement made the ARM64 single-thread batch-64 control regress to about 0.65x, and still cost two consumer release stores per XGKICK in the real producer/consumer design. | The legacy design amortized byte-return atomics at 64 KiB; the new exact queue did not. A packed 64-bit read/byte publication fixed single-thread cost but was repeatedly slower in the representative two-thread handoff, so the correct fix was batching plus cache-line separation, not packing. | `pcsx2/MTVUPathQueue.h` now publishes byte retirement in conservative 64 KiB batches with descriptor retirement still exact; byte and descriptor producer-visible counters are on separate cache lines. `pcsx2/MTGS.cpp` flushes before sleeping for XGKICK work, before exposing an empty ring read position, and after ring drain. | `test_mtvu_transport` covers exact-after-flush accounting, staged publication, automatic threshold publication, wraparound, publication ordering and concurrent producer/consumer behavior. The publication fixture now flushes before waiting and reproduced/closed the deadlock otherwise possible with staged bytes. ASan+UBSan and TSan pass; full host suites pass; final PS4 compile/link/import validation passes. | Five-process host medians versus legacy control: 1.10x batch-1, 1.13x batch-64, 1.31x batch-1024, 22.05x two-thread. Prior exact-queue two-thread result was about 16.16x; batch-64 is no longer a regression. These are synthetic transport numbers only. | Physical PS4 validation is still required with GoW2-class VU saturation. The watermark can overstate occupancy by less than 64 KiB while active; this is deliberate conservative backpressure. Future changes must preserve the consumer flush-before-wait contract. |
| neGcon analog `I`/`L` packet fixture failed four expectations. | The fixture drove digital L1 while expecting analog L byte 255. In `PadNegcon`, `PAD_L` is bound to generic L2; the Pop'n chord also leaked into the neGcon sample. | `ps4/tests/test_pad_protocol.cpp`: corrected fixture drives physical Cross for analog `I`, physical L2 for analog `L`, and keeps the Pop'n fixture independent. Production mapping unchanged. | `test_pad_protocol` now passes neGcon twist/analog-button checks, including sanitizer runs from the earlier focused verification. | Host protocol confidence only; no gameplay measurement. | Requires console verification with a game that uses neGcon analog inputs. |
| Specialty controller types could not be selected through the product settings path. | `Pad1/Type` existed in PCSX2 config but had no schema/native/companion row. | Added advanced live `Pad1/Type` choice in `caliza/core/settings_schema.cpp`; generic backend validation/mutation covers global and game scope; companion schema/static table expose DualShock 2, Guitar, Jogcon, neGcon and Pop'n. Added serializable-name coverage in `pcsx2/SIO/Pad/PadTypes.h` and `test_pad_protocol.cpp`. | `test_settings_schema` inventory/hash, `test_console_backend` global/game mutation/projection checks, web smoke assertions, serial packet fixtures for each specialty pad. | Host-verified settings write/projection and serial responses. No hardware gameplay claim. | Live type changes recreate/eject the emulated controller in PCSX2 logic, but direct `Pad::LoadConfig` construction remains coupled to core globals and is not independently host-linked. Multitap slots remain DualShock 2. Console validation required. |
| Player 2-4 input was not isolated while the pause menu was open or closing. | Pause capture ran only in the player-1 branch; extra ports were applied directly later in the pad loop. | `ps5/coreorbis/main-boot.cpp` now carries the capture state across the iteration and neutralizes extra ports. `orbis_padmap::UpdateExtraPauseCapture` keeps each extra port neutral after close until its buttons/triggers are released. | Focused `test_pad_map` checks capture latch, held-button suppression, trigger suppression and release recovery; full `run-host-tests.sh` and the PS4 compile/link/import validation pass. | Prevents host-modelled menu input leakage for multiplayer ports. No performance impact expected; logic is a few scalar comparisons per 4 ms poll. | Continuous sticks do not hold the release latch, matching existing player-1 close-capture design. Behavior on real controllers/menu timing requires PS4 validation. |
| Right-stick dead-zone behavior had incomplete regression coverage. | Existing padmap test used an invalid 60% right-dead-zone value and therefore validated rejection/clamping more than the valid independent right-stick path. | `ps5/coreorbis/tests/padmap/test_pad_map.cpp` now checks a valid 20% right radial dead zone, stretched response outside it, and application before stick swapping. | Focused `test_pad_map`: PASS. | Test hardening only; no production behavior change. | The additional fixed ten-count host drift allowance in `CalizaPadInput.h` is deliberate but means small-stick feel needs console tuning/validation. |
| Potential dropped short ordinary button presses. | Latest coherent sample semantics intentionally represent instantaneous state; only the persistent Analog mode toggle accumulates edges. | No production change after audit. Existing analog short-tap and packet atomicity coverage retained. | `test_pad_protocol` covers a short Analog tap, exact packet state, release correctness and 10,000 concurrent publish/poll transactions. | Avoids introducing artificial post-release button latency. | Very short taps can still fall between guest polls, especially under slowdown. Do not claim input perfection without hardware capture/response testing. |
| Hotplug of an initially absent but already assigned controller. | Handles are opened at boot and retried periodically if open failed. Disconnects publish neutral input. | Existing `main-boot.cpp` retry/neutral logic retained. | Host code inspection; no physical hotplug test possible here. | Unknown on hardware. | The PS4 connected-byte offset is PS5-derived and deliberately fails open until a nonzero byte is observed. Must be validated with real connect/disconnect cycles. |
| New users/controllers after game start. | User enumeration and multitap slot assignment are boot-time because multitap wiring and PCSX2 pad types are configured there. | No change. | Host code inspection. | Limitation documented. | A user who logs in after boot is not dynamically assigned. Changing this needs careful console testing of user-service lifetime and pad-type recreation. |

## Immediate next hardware-validation checklist

When an authorized PS4 target exists, use legally owned games/BIOS and `ps4/CONSOLE-QA.md`:

1. Verify player-1 controller detection, connected-byte behavior, disconnect/reconnect neutralization and no stuck buttons.
2. Verify pause menu open/close with player 1 and simultaneous player-2 input in a multiplayer-capable game; confirm no menu-originated press enters gameplay and normal input resumes after release.
3. Verify DualShock 2 default behavior, pressure modifier, triggers, stick diagonals/dead zones and guitar/neGcon/Jogcon/Pop'n serial behavior in games designed for those peripherals.
4. Verify live `Pad1/Type` switching ejects/reconnects cleanly in a running game, including save/load state afterward.
5. Verify boot-time multitap assignment for port 1 and port 2, plus behavior when a controller appears after boot but belongs to an already logged-in user.
6. In a GoW2-class VU-saturated scene, compare baseline and candidate PATH1 ring stalls, backlog high-water marks, VU busy time, EE ring spin/yield, sustained speed and frame-time percentiles. Confirm the batched byte watermark does not increase ring stalls or cause savestate/reset failures.
7. Capture `boot.log`, `emulog.txt` and `settings.log`, then analyze both baseline and candidate with `ps4/tools/analyze_run.py` before making any compatibility claim.
