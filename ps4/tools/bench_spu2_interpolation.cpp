// SPDX-License-Identifier: GPL-3.0-or-later
// Host experiment only. Scalar expression from PCSX2's SPU2/Mixer.cpp.
// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <smmintrin.h>
#include "pcsx2/SPU2/interpolate_table.h"

struct Voice
{
    int32_t fifo[32];
    unsigned pos, phase;
};

static inline int32_t scalar(const Voice& v, unsigned tick = 0)
{
    int32_t sum = 0;
    for (unsigned i = 0; i < 4; ++i)
        sum += (interpTable[(v.phase + tick * 13) & 255][i] * v.fifo[(v.pos + tick + i) % 32]) >> 15;
    return sum;
}

static inline int32_t packed(const Voice& v, unsigned tick = 0)
{
    unsigned p = (v.pos + tick) & 31;
    if (p > 28)
        return scalar(v, tick);
    __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(v.fifo + p));
    __m128i w = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(interpTable[(v.phase + tick * 13) & 255].data()));
    __m128i y = _mm_srai_epi32(_mm_mullo_epi32(x, _mm_cvtepi16_epi32(w)), 15);
    y = _mm_add_epi32(y, _mm_srli_si128(y, 8));
    return _mm_cvtsi128_si32(_mm_add_epi32(y, _mm_srli_si128(y, 4)));
}

template<int32_t (*kernel)(const Voice&, unsigned)>
__attribute__((noinline)) uint64_t batch(const Voice* voices, int count, unsigned tick)
{
    int64_t total = 0;
    for (int i = 0; i < count; ++i)
        total += kernel(voices[i], tick);
    return static_cast<uint64_t>(total);
}

int main()
{
    constexpr int n = 48, rounds = 524288, trials = 11;
    Voice voices[n]{};
    uint32_t seed = 42;
    auto random = [&]() { return seed = 1664525u * seed + 1013904223u; };
    for (auto& v : voices)
    {
        for (auto& x : v.fifo)
            x = int(random() >> 16) - 32768;
        v.fifo[31] = -32768;
        v.fifo[0] = 32767;
        for (v.pos = 0; v.pos < 32; ++v.pos)
            for (v.phase = 0; v.phase < 256; ++v.phase)
                if (scalar(v) != packed(v))
                    return 1;
        v.pos = random();
        v.phase = random() & 255;
    }
    double timings[2][trials];
    uint64_t expected = 0;
    for (int trial = -1; trial < trials; ++trial)
        for (int j = 0; j < 2; ++j)
        {
            int k = (trial + 1 + j) % 2;
            auto run = k ? batch<packed> : batch<scalar>;
            uint64_t hash = 0;
            auto start = std::chrono::steady_clock::now();
            for (int t = 0; t < rounds; ++t)
                hash = (hash * 1099511628211ULL) ^ run(voices, n, t);
            double elapsed = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
            if (trial == -1 && j == 0)
                expected = hash;
            if (hash != expected)
                return 2;
            if (trial >= 0)
                timings[k][trial] = elapsed / (rounds * n);
        }
    std::printf("%d exact comparisons, hash %016llx\n", n * 32 * 256, (unsigned long long)expected);
    for (int k = 0; k < 2; ++k)
    {
        auto& t = timings[k];
        std::sort(t, t + trials);
        std::printf("%s ns/voice p50 %.3f [%.3f, %.3f]\n", k ? "SSE4.1" : "indexed", t[trials/2], t[0], t[trials-1]);
    }
}
