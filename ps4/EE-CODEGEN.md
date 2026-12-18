# EE recompiler measurements · December 2026

## Round 3 · integer register pressure vs `8ed810e`

The [backward pass](../pcsx2/x86/EEOverwrite.h) identifies a last read whose source will be overwritten by straight-line integer code. When the allocator renames that register, the old low word pair can stay out of memory. The pass stops at loads, stores, conditional writes, branches, trapping operations and unknown instructions. The global conservative writeback policy stays enabled. Blocks with breakpoint or memcheck entry and builds with dynamic patches active use the original path.

A run of at least 12 eligible register arithmetic instructions may borrow RCX, RDX and RDI once the normal register pool is full. Only the listed emitters are eligible. They leave these registers untouched apart from allocator operands. RAX stays reserved. The last instruction returns all three registers and writes back dirty values before any subsequent instruction. Keep this list in sync with scratch usage if an emitter changes. An adjacent ANDI and SLL also skip sign extension when the mask proves the shifted sign bit is clear.

### Host measurements

The x86-64 harness used production backpropagation, priority updates and EE emitters. Execution replays the generated bodies on an Apple Silicon Mac under Rosetta. Each column gives the median of 33 paired percentage differences after warm-up in three batches of 11 alternating pairs, with the reverse comparison normalized to the same baseline. The repeat used new runs of both orders. These are synthetic inputs. The Jaguar column is LLVM MCA 17 targeting btver2, 100 iterations. Loads and stores count static 64-bit GPR accesses relative to RBX. Neither the host times nor the model measure frame rates.

| Block | GPR loads / stores before → after | x86 bytes | A/A | A/B | B/A | Repeat A/B and B/A | Modeled cycles |
|---|---|---|---:|---:|---:|---|---|
| Pixel packing | 6 / 58 → 6 / 10 | 653 → 419 | +0.5% | −41.8% | −42.2% | −42.2%, −41.9% | 8,857 → 5,759 |
| 12-register arithmetic | 33 / 33 → 12 / 12 | 636 → 466 | 0.0% | −19.9% | −19.3% | −19.4%, −17.4% | 9,358 → 7,260 |
| 16-register arithmetic | 62 / 61 → 43 / 43 | 992 → 839 | −0.4% | −27.7% | −27.7% | −28.3%, −27.1% | 13,960 → 12,159 |
| Ring | 20 / 26 → 7 / 14 | 775 → 652 | −3.2% | −17.1% | −17.4% | −16.6%, −14.5% | 11,359 → 9,909 |
| Mixed integers | 2 / 28 → 2 / 14 | 738 → 682 | +1.0% | +1.1% | +1.8% | +3.9%, −0.1% | 8,912 → 8,212 |
| Masks and shifts | 1 / 26 → 1 / 10 | 634 → 552 | +0.8% | +1.3% | +2.0% | −1.3%, +0.9% | 9,008 → 7,909 |
| Six-register control | 1 / 5 → 1 / 5 | 712 → 712 | +2.3% | −0.1% | −0.3% | −0.2%, +0.3% | 10,358 → 10,358 |

The ring's dirty evictions dropped from 19 to 4. Earlier runs had much higher host noise and smaller gains on this workload. The mixed integer and mask tests have possible small slowdowns on Rosetta. Verify both on hardware. Compilation timing varied with process order, so no compilation speedup is claimed. Preferring overwritten registers for eviction and folding a second operand directly from memory were discarded. The latter saved instructions but slowed the ring by about 15–17% in both orders. Borrowing registers in short runs also regressed a zero-store workload.

### Correctness

Run `bash ps4/tools/bench-ee.sh` for the persistent tests, including overwrite barriers, register lifetime, 2,097,152 mask/shift cases and the existing next-use differential check. A supplementary local harness compared 4,096 random blocks and 2,048 high-pressure blocks with an independent interpreter on two seeds each, including PC, full GPRs and 64 KiB of RAM. A separate protected-memory test used all three borrowed registers before memory operations. It checked the release boundary, handled 165 faults in 840 executions, resumed at the same host instruction and detected intentional RSI corruption in a negative control.

PS4 gameplay, Orbis fault handling, peripheral effects, audio, image hashes and dynamic-patch titles still need hardware verification. Compare the same package pair, CRC, save, inputs, settings, warm-up and frame range. Prioritize Hit & Run PAL on foot separately from its pre-Start hang, Crash Twinsanity PAL and Burnout 3.

---

## Round 2 · compilation and EE code cache vs `9d29702`

The [allocator](../pcsx2/x86/EENextUse.h) remembers the next read or write of each EE integer register while the analysis window advances. It still uses the original search for the final eight instructions and for other register classes. The cache expires at block boundaries, on a changed window end or when the cursor moves backwards. The [differential test](tests/test_ee_next_use.cpp) compares 720,896 allocator counters against the original scan, including rewinds and reuse of the same analysis storage. Run `bash ps4/tools/bench-ee.sh` for this check, guard mutations and IOP argument-width tests.

A separate x86-64 harness under Rosetta compiled 12 synthetic instruction streams using the EE backpropagation pass, register allocator and instruction emitters. All 12 had byte-identical output with both search algorithms. The table shows the change in compilation time per block. Each column gives the median of 33 paired percentage differences after warm-up, in three alternating batches of 11. The reverse order is normalized to the same baseline. The harness includes instruction analysis and code emission. It excludes block discovery, game execution and cache invalidation.

| Input | EE instructions | A/A | A/B | B/A | Repeated A/B | Repeated B/A |
|---|---:|---:|---:|---:|---:|---:|
| Short control | 5 | −5.6% | −0.5% | −2.4% | −0.7% | −6.0% |
| Low pressure | 100 | −4.1% | −7.2% | −13.4% | −13.2% | −9.9% |
| Nine live registers | 176 | +2.2% | −23.1% | −23.0% | −24.3% | −28.3% |
| Mixed integers | 78 | +1.9% | −16.2% | −19.4% | −19.8% | −23.8% |
| Loads and XOR | 76 | +5.6% | −19.7% | −17.9% | −25.3% | −21.8% |
| Masks and shifts | 82 | +3.9% | −42.0% | −43.9% | −37.2% | −47.6% |

Host scheduling caused large outliers in individual batches. Treat small differences as inconclusive. The original ninth-register benchmark used simplified liveness. With production lookahead the same synthetic loop has 21 GPR loads with eight host registers and one with nine. Its execution-time improvement from the earlier test did not reproduce consistently under this setup. These counts describe the emitted block and give no measure of how frequently a game executes it.

The [entry guard](../pcsx2/x86/EEBlockGuard.h) keeps private immutable reference bytes and shares only the failure path. The path recovers the physical PC from the live pointer in RAX plus a per-mapping offset. Matching length, offset and dispatch target are required. The table is cleared with the EE cache. It costs about 2 KiB outside the code cache on x86-64.

| 256 guards including test body | `7c0632a` | `9d29702` | Round 2 | Hot bytes vs `9d29702` |
|---|---:|---:|---:|---:|
| 4–28 bytes | 16,287 | 18,499 | 14,515 | 9,792 unchanged |
| Mixed | 48,304 | 49,127 | 45,335 | 24,100 unchanged |
| Medium | 80,659 | 80,659 | 76,819 | 39,184 unchanged |

A 40 MiB test cache with a 64 KiB reserve plus 1 KiB of headroom and a three-byte return body first filled at 579,606 vs 744,469 short guards. One million emissions per distribution still caused 1, 4 and 7 resets respectively on both versions. All 1,004 sampled mutations per distribution triggered the expected discard PC and size, then passed again after restoration. This isolates guard storage. Real block bodies, invalidations and compilation rates depend on the title.

The IOP emitter now zero-extends byte and halfword writes before calling C. A host test caught upper bits reaching a callback and checked 18 cases including dirty RSI. A supplementary EE memory test ran 840 executions across fastmem off, on, marked-faulting and patched accesses. It trapped 165 protected-page faults, generated production backpatches and restarted the test block with restored input. Removing the RSI save in the test produced a register mismatch. Actual console fault resumption, guest exceptions and peripheral side effects remain unverified.

Rejected alternatives included using EAX for zero stores, caching the shortest searches and replacing constant-register AND masks with MOVZX. Smaller code or fewer spills alone did not establish faster execution. No new PS4 frame times or FPS were measured. Prioritize Hit & Run PAL on foot separately from the pre-Start hang, Crash Twinsanity PAL and Burnout 3 with identical settings, saves, inputs, warm-up, frame range, audio and image checks.

---

## Small-block integrity guards and 9th EE GPR (`rsi`) · follow-up to 7c0632a

- **4–28 byte block guards ([EEBlockGuard.h](../pcsx2/x86/EEBlockGuard.h)).** Lowered `MinBytes` from 32 to 4 so every single-page block up to 512 bytes uses a cold 16-byte discard stub at the top of the EE cache instead of executing hot `arg1reg`/`arg2reg` setup moves on every entry. Blocks of 4–12 bytes use compact scalar comparisons without reading past page boundaries; 16–28 byte blocks use the fixed 128-bit SSE guard.
- **9th allocatable EE GPR under fastmem ([iCore.cpp](../pcsx2/x86/iCore.cpp), [iR5900LoadStore.cpp](../pcsx2/x86/ix86-32/iR5900LoadStore.cpp)).** On SysV x86-64 (PS4), fastmem loads/stores use only `arg1reg` (`rdi`) for the effective address and never touch `arg2reg` (`rsi`). Hardened the unaligned-store preload sites (`SWL`/`SWR`/`SDL`/`SDR`, `allow_preload = false`) and allowed `rsi` allocation when `CHECK_FASTMEM` is active, expanding the allocatable EE GPR pool from 8 (`r8..r15`) to 9 (`rsi, r8..r15`) and dropping REX prefixes on 32-bit `esi` operations.

### Independent host and Jaguar (`btver2`) comparisons against `7c0632a`

Two independent x86-64 binaries (base `7c0632a` vs candidate) executed under Apple Silicon Rosetta in three independent batches of 11 alternating pairs after warm-up, paired with `llvm-mca-21 -mtriple=x86_64 -mcpu=btver2` modeling of the emitted machine code. **No physical PS4 gameplay result is included here.**

| Workload | Hot x86 bytes (base → cand) | Rosetta median (3×11 pairs) | Jaguar `btver2` MCA cycles |
|---|---:|---:|---:|
| Small guards (4–28 B, 256 spans) | 15,516 → 9,792 (−36.9%) | 1.8327 → 1.4591 ns/block (−20.4%) | −31.9% to −45.5% (100 iters) |
| EE 9-live-register loop (`reg9`) | 2,252 → 1,232 (−45.3%) | 49.9458 → 15.7197 ns/iter (−68.5%) | 2,999 → 1,826 (−39.1%, 10 iters) |
| EE 8-live-reg + zero stores (`store0`) | 1,042 → 677 (−35.0%) | 14.0291 → 7.6938 ns/iter (−45.2%) | 1,270 → 858 (−32.4%, 10 iters) |
| EE mixed ALU/compare/mask (`intmix`) | 839 → 763 (−9.1%) | 9.1894 → 8.2558 ns/iter (−10.2%) | 1,020 → 947 (−7.2%, 10 iters) |
| EE 6-live-reg control (`reg6`) | 752 → 712 (−5.3%) | 7.1643 → 7.1758 ns/iter (+0.2%, in noise) | 1,043 → 1,043 (0.0%, 10 iters) |

### Discarded experiments

- **4-lane `ORPS` tree reduction in `EEBlockGuard` (32–512 B):** Rosetta improved −5.3% on wide M4 load ports, but Jaguar `btver2` (1 load/cycle) is load-port bound (+0.0% to +0.1% cycles). Discarded.
- **`SLT`/`SLTI` via `setcc al` without temp GPR (with and without `xor eax, eax`):** Without `xor eax, eax`, partial-register writes to `al` caused a false dependency chain (+9.35% regression on Rosetta). With `xor eax, eax` and 9 GPRs already avoiding spills on later rounds, the 4-instruction sequence regressed both Jaguar MCA (+4.0%) and Rosetta (+8.71%). Discarded.
- **Contiguous 16-byte FIFO load inside `pcsx2/SPU2/Mixer.cpp` (`GetVoiceValues`):** Bit-exact across all 7 `spu2mix_harness` scenarios, but inlining the wrap branch across 4 `MixVoice` sites added 33 instructions to `spu2Mix` (2,220 → 2,253) and regressed real mixer throughput by +0.67% to +1.48% (A/A noise < 0.35%). Discarded.

---

## Block integrity checks · follow-up to ac98950

The [EE entry check](../pcsx2/x86/EEBlockGuard.h) compares 16 bytes at once. MOVUPS, XORPS and ORPS treat the data as raw bits. PTEST catches any difference, including a change to the sign bit alone. A four-byte remainder uses CMP. Longer tails overlap the previous vector without reading past the end. Separate immutable copies prevent later compilations of overlapping blocks from hiding changes. Copies and discard stubs use the upper end of the existing 40 MiB EE cache and reset with the code. The scalar path remains for blocks outside 32–512 bytes, page crossings and low cache space.

### Local comparison

Run `bash ps4/tools/bench-ee.sh /path/to/private-ee-text` on x86-64 or Rosetta. The [test](tests/ee_guard_test.inl) compares the prior scalar prologue against the current emitter on the same first 256 eligible spans from Rumble Racing PAL (SLES-50120). The sampler estimates boundaries from branches plus delay slots or page ends. It does not execute guest code or weight spans by gameplay frequency. Each timed sample checks 256 unchanged spans 10,922 times after one warm-up. Three runs of 11 alternating pairs on Apple Silicon under Rosetta gave these medians in milliseconds.

| Emitter setting | Run 1 | Run 2 | Run 3 |
|---|---:|---:|---:|
| SSE | 4.663 → 3.148 | 4.659 → 3.149 | 4.547 → 3.017 |
| AVX | 4.777 → 3.191 | 4.696 → 3.155 | 4.789 → 3.124 |

Both modes emit the same compact SSE guard. A VEX variant regressed in all three mixed runs under Rosetta and was discarded. Executed guard code shrank from 39,874 to 19,541 bytes. Total storage including references, discard stubs and identical harness jumps was 41,160 → 41,051 bytes. The 32-byte-only case uses 3.6% more total space. Cache pressure depends on block distribution.

Execution checks cover 2,632,960 single-bit mutations across 121 sizes, five placements and both emitter settings, plus paired changes, restoration, protected page boundaries, discard arguments, overlapping versions and cache reuse. For PS4, compare with ac98950 on identical saves, inputs, settings, warm-up and frame ranges. Verify frame hashes, audio, EE time and cache resets after scene changes. The host timings measure only the entry checks. PS4 gameplay performance is unknown.

---

# Earlier integer and dispatch work

The earlier local PS4 candidate was built from `a3a998e`. The [previous audit](MACHINE-CODE-AUDIT.md) identified EE code as a large share of two historical profiles. **There is no physical PS4 result for this candidate.** No FPS projection follows from the host tests.

## What changed

- Select LEA for additions with different destination and source registers. Use the same rule for effective addresses. Handle the mandatory SIB byte for R12 and displacements on R13. Use MOVZX for byte and word masks and avoid redundant extension after a nonzero logical right shift.
- Generate exact shifts or reciprocal products for constant divisors. Use the EE zero and overflow rules and retain both HI and LO. Fix signed constant folding, where a negative quotient could overwrite the remainder, and the emitter encoding for immediate IMUL.
- Carry register jump targets through EDX while maintaining the architectural PC. Events reload the PC. Conditional branches retain the previous delay-slot implementation.
- Visit only dirty constant registers during block generation. Keep the existing writeback order, cycles, event boundaries and dead-value policy.

## Host results

Run `bash ps4/tools/bench-ee.sh` for deterministic synthetic inputs. Pass a private raw little-endian EE text section as the sole argument to sample instruction fields instead. The benchmark emits the earlier sequences modeled on `b55e685` and the new [integer helpers](../pcsx2/x86/EEInteger.h) side by side. It checks each result against a reference and compares final register hashes on every timed pair.

Apple Silicon with Rosetta, three runs of 11 alternating timed pairs each after warm-up. Times below are the range of reductions in the per-run median. Concurrent host activity caused substantial timing noise. Byte counts include the same harness on both sides.

| Workload | x86 bytes before → after | Median elapsed time reduction | Matching final hash |
|---|---:|---:|---|
| Integer mix | 64,200 → 51,840 | 11.8–25.1% | `d9cab6c1558b9a33` |
| Address calculations | 80,419 → 72,301 | 24.4–29.4% | `84540b8541c406f0` |
| Unsigned constant division | 9,295 → 8,143 | 48.1–55.7% | `f2839af73c4c9307` |
| Signed constant division | 13,647 → 10,255 | 32.8–59.5% | `5a2c5e4dbb8e96aa` |

The first two rows use the first 8,192 matching operations per category from Rumble Racing PAL (SLES-50120), repeated 32,768 times. The sampler preserves static order and immediates, maps register numbers modulo eight and assumes register-resident operands. It consumes addresses with XOR. It omits actual memory accesses, control flow, allocator decisions and game execution. The division rows use 256 operations over eight synthetic divisors repeated 131,072 times. They do not measure how often a game divides by constants.

LLVM-MCA 21 with `-mtriple=x86_64 -mcpu=btver2 -iterations=10` modeled the two straight-line bodies after removing the shared prologue and epilogue. The integer mix fell from 18,438 to 13,477 x86 instructions per pass and from 92,964 to 68,293 modeled cycles over ten passes. The address mix fell from 25,342 to 19,896 instructions and from 130,184 to 101,752 modeled cycles. This simulation omits cache effects, guest memory and event scheduling.

## Rejected experiment

Shortening the conditional jump over the fixed exit after a swapped delay slot saved four bytes. A separate control kept TEST identical on both sides and varied only the jump width. With four alignments and two code placements, the short version had higher median wall time in six of eight layouts under Rosetta (15 alternating pairs of 200,000 calls). This says little about Jaguar branch prediction. The candidate leaves the original conditional exits in place.

## Correctness and hardware follow-up

The [executable tests](tests/ee_integer_test.inl) checked 2,553,296 divisions, register overlaps, sign and zero extension, indirect dispatch, misalignment and event redirection. Additional local harnesses compared 100,000 constant masks against the previous generator with identical code bytes and register flags, and checked 1,179,648 SLL, SRL and SRA cases with all 32 shift amounts, memory inputs and register aliasing. The rejected branch experiment also passed 60 simulated exits. The host suites, parity and brand audits passed. The PS4 package validated with all 266 imports resolved. PKG SHA-256 `cc3577a4e9995a4789bbe608fcc804cd5ccd836be0cd2f031eac44ebdd51ec1b`.

For the hardware comparison use test.2 and this exact PKG on the same console. Match the game CRC, save, inputs, renderer, settings, warm-up and frame range. Start with Hit & Run PAL on foot. Compare EE busy time, VSync/s, frame hashes and audio continuity. Include a cold boot, state restore, an event-heavy scene and a return to the menu. Library boot reports alone cannot establish gameplay speed or correctness.
