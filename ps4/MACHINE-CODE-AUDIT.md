# PS4 machine code audit · December 2026

**Start with the EE recompiler.** It generates the code that occupies roughly half the samples in two PS4 traces of The Simpsons: Hit & Run. For a smaller, easily checked change, test one contiguous load in the SPU2 mixer. The compiler already emits vector arithmetic. Most of the remaining opportunities involve moving fewer values, shortening common paths and preserving timing.

The experiments below are separate from [test.2](https://github.com/felipebasurto/caliza/releases/tag/v0.7.0-test.2). That build has no new assembly optimizations over test.1. No physical PS4 timing for either release was available for this audit.

## Evidence and limits

- Historical physical PS4, Hit & Run PAL, SLES-51897, CRC 73E68475, build `384ebedc11d633c83d7c6f9fd2ddf4c5557df3d4`. Two archived EE-thread traces contain JIT registrations, so the generated code can be classified without guessing symbols from a newer binary. Each column below uses the entire file, including startup and transitions. The traces have a requested 1 ms period. Profiling overhead and skipped samples prevent conversion to elapsed time.
- A separate archived measurement in the same game at stock EE and paraLLEl-GS recorded 18.73 presentations/s over ticks 291–296 and 303–310 (14.042 s), median EE busy 998 ms/s, GPU busy 166.5 ms/s. The [matched renderer runs](https://github.com/felipebasurto/caliza/blob/game-tests/renderers.csv) also show 19.29 vs 19.37 emulated VSync/s on foot. Those are different counters and runs. An EE bottleneck is plausible here. Other games need different controls.
- A previously symbolized 3,594-sample EE excerpt provides the function ranking below. It may overlap the full profiles. Its exact scene boundaries are unknown. Treat percentages as leads for this title, never as expected FPS gains.
- Static counts come from the unstripped PS4 executables for test.1 (`8556622`) and test.2 (`2635d24`). All 11 rows match across builds. ELF SHA-256 values are `da874f85710d97a52b0b01cf597fa7a8247c138b9c229a81fe68eb834a4fa2a7` and `70febf3cc2758159d2fdc688a5101c4fe2d9a13f81455a48b8c261d2fa2c7f7b` respectively. The ELF excludes runtime-generated blocks. Counts include cold paths and padding. Branch counts say nothing about misprediction frequency.

| EE thread sample distribution | First trace | Second trace |
|---|---:|---:|
| Total samples | 73,813 | 17,571 |
| EE-generated blocks | 50.56% | 47.91% |
| IOP-generated blocks | 1.90% | 2.68% |
| VU0-generated blocks | 0.62% | 0.42% |
| Named generated helpers | 2.36% | 2.39% |
| Distinct sampled guest EE addresses | 6,570 | 3,084 |
| Hottest guest EE block, share of all samples | 0.70% | 1.09% |
| Hottest 10 combined | 3.94% | 6.73% |
| Hottest 100 combined | 13.45% | 16.52% |
| EE samples in blocks larger than 256 host bytes | 23,681 of 37,318 | 4,809 of 8,419 |

Five and one JIT samples respectively lacked a matching registration. A long block has more opportunities to be sampled. These counts do not establish an instruction-cache problem. Competing hypotheses include register traffic, costly guest operations and memory latency.

## Ranked experiments

| Priority and source | Observation | Smallest useful experiment and rejection test |
|---|---|---|
| 1. [EE block exits](../pcsx2/x86/ix86-32/iR5900.cpp#L1139) and [event checks](../pcsx2/x86/ix86-32/iR5900.cpp#L1638) | The short profile puts 49.33% in EE blocks and just 1.25% in the EE dispatcher. Direct branches already link. Both branch paths request a full flush. | Count actual stores to guest registers, immediate PC writes and reloads in the linked successor. Rank by sampled hits. First eliminate provably redundant writes inside a block. For a cross-block experiment, restrict to a known direct successor with a compatible register map and a canonical exit on event, exception, invalidation and indirect jump. Preserve delay slots and cycle math. Differential-check register, memory and event traces, including self-modifying code. |
| 2. [VIF1 decode](../pcsx2/Vif_Transfer.cpp#L38) and [MTVU submission](../pcsx2/MTVU.cpp#L1076) | 3.09% + 2.39%. Common whole UNPACK commands already bypass generic dispatch. | Histogram command lengths, alignment, ring waits and contiguous non-IRQ runs. For dominant sizes specialize the header + data copy using 128-bit loads and stores. Keep the existing publication boundary and generic paths on stalls, IRQ, invalid mode or wrap. Compare packet bytes, VU memory, read positions and interrupts. In God of War II check VU busy and EE waits before optimizing the producer. |
| 3. [SPU2 interpolation](../pcsx2/SPU2/Mixer.cpp#L289) | Mixer 5.04%, of which interpolation is only a fraction. Concrete prototype below. | Replace four indexed loads on non-wrapping positions. Require exact PCM through loop, key-on, pitch changes, silence, saturation, reverb and state restore. Compare mixer time and whole-game speed separately. |
| 4. [GIF path](../pcsx2/Gif_Unit.h#L348) and [arbitration](../pcsx2/Gif_Unit.h#L835) | Copy 2.09%, Execute 2.03%, ExecuteGSPacket 1.14%. These functions also wait, realign and synchronize. | Separate wait time from copy time. Count bytes per packet and realignments. Test a straight-line small-packet path only when there is contiguous space and established credit. Preserve EOP, PATH order, overlap-safe realignment and read credits. Check GS packet hashes, frame hashes and hangs with MTVU on and off. |
| 5. [Event scheduler](../pcsx2/R5900.cpp#L416) | 4.34%, 171 static conditional jumps. Exception, timer and DMA ordering are observable. | Instrument taken paths. Move infrequent tracing and exceptional work out of line, then compare emitted bytes and branch layout. Reject any changed interrupt order, timer edge or IOP synchronization. Never skip events to raise the counter. |
| 6. [Movie decoding](../pcsx2/IPU/IPU_MultiISA.cpp#L1954) | Large worker, absent from the ten hottest functions in this excerpt. Test.1 already reuses converted blocks across stalls. | Capture the Gregory Horror Show opening and tutorial separately, then Scandal and Dawn of Mana. Split decode, CSC, packing and FIFO stalls. Only vectorize a measured conversion bottleneck. Use clip, sign, dither and partial FIFO cases in [the exact-output test](tools/test_ipu_output.py), plus matching video frames and audio sync. |

**Budget check.** If the EE-generated half of the thread took 10% less time, overall EE time would fall by about 5%, assuming everything else stays fixed. Even halving the entire mixer would save only 2.52% of the sampled thread in the short excerpt. Interpolation saves a fraction of that. The frame rate can still be limited by another thread or the GPU.

### Static inventory

| Function | EE excerpt | Instructions | Conditional jumps | Calls |
|---|---:|---:|---:|---:|
| spu2Mix | 5.04% | 2,228 | 223 | 105 |
| _cpuEventTest_Shared | 4.34% | 1,092 | 171 | 46 |
| vifTransferLoop<1> | 3.09% | 472 | 58 | 12 |
| VifUnpackWhole | 2.39% | 156 | 14 | 2 |
| CopyGSPacketData | 2.09% | 255 | 45 | 6 |
| Gif_Unit::Execute | 2.03% | 477 | 92 | 12 |
| DoReverb | 1.31% | 901 | 105 | 3 |
| vifMFIFOInterrupt | 1.22% | 423 | 65 | 20 |
| ExecuteGSPacket | 1.14% | 239 | 28 | 2 |
| TDStretchSSE::calcCrossCorr | 1.09% | 57 | 2 | 0 |
| IPUWorker | outside top 10 | 22,181 | 1,500 | 388 |

**Defer** a wholesale rewrite of [OrbisCopy](../pcsx2/OrbisCopy.h), SoundTouch, reverb or the software rasterizer. The copy helper already handles 64-byte chunks with four 128-bit vectors. The cross-correlation loop already uses SIMD. The 15 static integer divides in [reverb](../pcsx2/SPU2/Reverb.cpp#L72) include fallback paths. Power-of-two lengths use masking, and normal other lengths reuse a remainder. Count actual fallbacks first. Software scanline work needs its own software-renderer trace and matching image hashes.

## Tested prototype · SPU2

The PS4 compiler already emits `vpmovsxwd`, `vpmulld`, `vpsrad 15` and two `vphaddd` instructions. Before that, it assembles one vector with four masked indices, a `vmovd` and three dependent `vpinsrd` instructions. Positions 0–28 of the 32-entry signed 32-bit FIFO permit one 16-byte load. Positions 29–31 keep the existing wrapped indexing. Each product must shift before addition. Pairwise multiply-add followed by one shift changes rounding.

[Host experiment](tools/bench_spu2_interpolation.cpp), Apple Silicon running x86-64 through Rosetta, Apple Clang 21, 48 synthetic voices and the production coefficient table. One warm-up pair and 11 alternating timed pairs per build, 524,288 steps per trial. Each pair uses identical inputs. All 393,216 direct comparisons passed across every phase and position, including signed extremes. Both timed paths produced `759bc84eab3b7000`.

| Host compile option | Indexed median ns/voice | Contiguous median ns/voice | Reduction |
|---|---:|---:|---:|
| -msse4.1 | 1.139 | 0.802 | 29.6% |
| -march=btver2 | 1.612 | 1.102 | 31.6% |

Within each row the compiler can vectorize both variants. LLVM-MCA 21's Jaguar model for the [isolated sequences](tools/spu2_interpolation_mca.s) estimates 10.0 cycles of reciprocal throughput for the indexed sequence, 7.0 for a manual shift/add reduction and 5.5 for a folded memory multiply with horizontal adds. The model omits wrap handling, branch misses, cache effects and surrounding code. Prefer the compiler-folded version for the next physical test. Neither model nor Rosetta measures PS4 speed.

## Reproduce

From the repository root, use local, trusted profile files and the **matching** unstripped ELF for any symbol attribution. Keep dumps and game data private.

```sh
python3 ps4/tools/audit_jit_samples.py "$PROFILE"
python3 ps4/tools/eeprof.py "$PROFILE" --elf "$MATCHING_ELF" --top 10
llvm-objdump-21 -d --demangle --no-show-raw-insn --x86-asm-syntax=intel "$ELF" | python3 ps4/tools/audit_hot_code.py
llvm-mca-21 -mtriple=x86_64 -mcpu=btver2 -iterations=100 ps4/tools/spu2_interpolation_mca.s
for isa in -msse4.1 -march=btver2; do
  clang++ -O3 -std=c++17 -arch x86_64 "$isa" -I. ps4/tools/bench_spu2_interpolation.cpp -o /tmp/caliza-spu2
  /tmp/caliza-spu2
done
```

For the first console comparison, record both package hashes, same disc/CRC, stock EE, MTVU, renderer, native sampling, same save and scripted input. Warm 520 VSyncs before restoring the Hit & Run street scene. Alternate A/B and B/A for five pairs over the same guest frame interval. Capture timing without profiling or readback. Repeat separately for frame and PCM hashes, controller response and restore. Report median and spread, VSync/s, presentations/s, EE/VU/GPU busy and wait times. Reject changes within run-to-run noise or with any unexplained state or output difference. Use Burnout 3 as a second EE workload and God of War II as a VU-heavy control. Keep the loading stall in [#17](https://github.com/felipebasurto/caliza/issues/17) separate from the street test. See the [nine game checks](PERFORMANCE-TEST-07.md).
