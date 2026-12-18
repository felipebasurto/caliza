# EE recompiler measurements · December 2026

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
