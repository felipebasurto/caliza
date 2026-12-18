# EE recompiler measurements · December 2026

The local PS4 candidate is built from `a3a998e`. The [previous audit](MACHINE-CODE-AUDIT.md) identified EE code as a large share of two historical profiles. **There is no physical PS4 result for this candidate.** No FPS projection follows from the host tests.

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
