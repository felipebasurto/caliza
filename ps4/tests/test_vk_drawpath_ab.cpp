// SPDX-FileCopyrightText: 2026 Caliza contributors
// SPDX-License-Identifier: GPL-3.0+
//
// Host A/B verification for Ronda 9 Vulkan draw-path & MTGS ring prefetch improvements:
//   1. VKStreamBuffer AlignUp division vs power-of-2 fast path (with non-pow2 negative control)
//   2. ApplyTFXState descriptor push fast path (avoiding 2 KiB stack builder on non-tex & single-tex draws)
//   3. MTGS ring-buffer packet walk with vs without lookahead prefetch

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
using Clock = std::chrono::steady_clock;

double ElapsedMs(Clock::time_point a, Clock::time_point b)
{
	return std::chrono::duration<double, std::milli>(b - a).count();
}

struct Stats
{
	double median;
	double min;
	double max;
};

Stats Summarize(std::vector<double> samples)
{
	std::sort(samples.begin(), samples.end());
	return {samples[samples.size() / 2], samples.front(), samples.back()};
}

__attribute__((noinline)) uint32_t AlignDiv(uint32_t v, uint32_t a)
{
	return (v + (a - 1u)) / a * a;
}

__attribute__((noinline)) uint32_t AlignFast(uint32_t v, uint32_t a)
{
	return (a & (a - 1u)) == 0 ? ((v + (a - 1u)) & ~(a - 1u)) : ((v + (a - 1u)) / a * a);
}

void TestStreamAlignAB()
{
	for (uint32_t a : {1u, 2u, 4u, 8u, 16u, 24u, 32u, 64u, 128u, 256u})
	{
		for (uint32_t v = 0; v < 512; ++v)
			assert(AlignDiv(v, a) == AlignFast(v, a));
	}

	constexpr int kRounds = 5;
	constexpr int kIters = 4000000;
	std::vector<double> div_ms, fast_ms, ctrl_div, ctrl_fast;
	volatile uint32_t sink = 0;
	uint32_t a_pow2 = 64u;
	uint32_t a_nonpow2 = 24u;

	for (int r = 0; r < kRounds; ++r)
	{
		{
			uint32_t off = 0;
			const auto t0 = Clock::now();
			for (int i = 0; i < kIters; ++i)
				off = (AlignDiv(off, a_pow2) + 48u) & 0x3fffffu;
			const auto t1 = Clock::now();
			sink = off;
			div_ms.push_back(ElapsedMs(t0, t1));
		}
		{
			uint32_t off = 0;
			const auto t0 = Clock::now();
			for (int i = 0; i < kIters; ++i)
				off = (AlignFast(off, a_pow2) + 48u) & 0x3fffffu;
			const auto t1 = Clock::now();
			sink = off;
			fast_ms.push_back(ElapsedMs(t0, t1));
		}
		// Negative control: non-power-of-2 alignment (24) takes same div path
		{
			uint32_t off = 0;
			const auto t0 = Clock::now();
			for (int i = 0; i < kIters; ++i)
				off = (AlignDiv(off, a_nonpow2) + 24u) & 0x3fffffu;
			const auto t1 = Clock::now();
			sink = off;
			ctrl_div.push_back(ElapsedMs(t0, t1));
		}
		{
			uint32_t off = 0;
			const auto t0 = Clock::now();
			for (int i = 0; i < kIters; ++i)
				off = (AlignFast(off, a_nonpow2) + 24u) & 0x3fffffu;
			const auto t1 = Clock::now();
			sink = off;
			ctrl_fast.push_back(ElapsedMs(t0, t1));
		}
	}
	(void)sink;
	const Stats s_div = Summarize(div_ms);
	const Stats s_fast = Summarize(fast_ms);
	const Stats s_cdiv = Summarize(ctrl_div);
	const Stats s_cfast = Summarize(ctrl_fast);
	std::printf("[A/B stream_align pow2=64] div=%.2f ms [%.2f..%.2f] | fast=%.2f ms [%.2f..%.2f] (%.2fx)\n",
		s_div.median, s_div.min, s_div.max, s_fast.median, s_fast.min, s_fast.max, s_div.median / s_fast.median);
	std::printf("[A/B stream_align ctrl=24] div=%.2f ms | fast=%.2f ms\n", s_cdiv.median, s_cfast.median);
	assert(s_fast.median < s_div.median);
}

struct MockImgInfo { uint64_t sampler, view; uint32_t layout; };
struct MockWrite { uint32_t sType; uint64_t pNext; uint64_t dstSet; uint32_t binding, arrayElem, count, dtype; const MockImgInfo* pImg; uint64_t pBuf, pTexel; };

struct BigBuilder
{
	std::array<MockWrite, 16> writes;
	std::array<MockImgInfo, 16> imgs;
	std::array<uint64_t, 16> views;
	std::array<uint64_t, 48> bufs;
	uint32_t nw = 0, ni = 0, nv = 0, nb = 0;
	BigBuilder() { Clear(); }
	void Clear() { nw = ni = nv = nb = 0; }
	void AddTex(uint32_t b, uint64_t v, uint64_t s, uint32_t l)
	{
		MockImgInfo& ii = imgs[ni++];
		ii = {s, v, l};
		MockWrite& w = writes[nw++];
		w = {};
		w.sType = 35; w.dstSet = 0; w.binding = b; w.count = 1; w.dtype = 1; w.pImg = &ii;
	}
};

static uint64_t s_push_hash = 0;

__attribute__((noinline)) void MockPush(uint32_t count, const MockWrite* w)
{
	uint64_t h = count;
	for (uint32_t i = 0; i < count; ++i)
		h ^= w[i].binding + w[i].pImg->view + w[i].pImg->sampler;
	s_push_hash += h;
}

__attribute__((noinline)) void ApplyOld(uint32_t flags, uint64_t view0, uint64_t samp0, uint64_t view1)
{
	BigBuilder b;
	if (flags & 0x7f)
	{
		if (flags & 1) b.AddTex(0, view0, samp0, 5);
		if (flags & 2) b.AddTex(1, view1, 0, 5);
		if (flags & 4) b.AddTex(2, view1, 0, 5);
		if (flags & 8) b.AddTex(3, view1, 0, 5);
		if (flags & 16) b.AddTex(4, view1, 0, 5);
		if (flags & 32) b.AddTex(5, view1, 0, 5);
		if (flags & 64) b.AddTex(6, view1, 0, 5);
		MockPush(b.nw, b.writes.data());
	}
}

__attribute__((noinline)) void ApplyNew(uint32_t flags, uint64_t view0, uint64_t samp0, uint64_t view1)
{
	if ((flags & 0x7f) == 1)
	{
		const MockImgInfo ii = {samp0, view0, 5};
		const MockWrite w = {35, 0, 0, 0, 0, 1, 1, &ii, 0, 0};
		MockPush(1, &w);
	}
	else if (flags & 0x7f)
	{
		BigBuilder b;
		if (flags & 1) b.AddTex(0, view0, samp0, 5);
		if (flags & 2) b.AddTex(1, view1, 0, 5);
		if (flags & 4) b.AddTex(2, view1, 0, 5);
		if (flags & 8) b.AddTex(3, view1, 0, 5);
		if (flags & 16) b.AddTex(4, view1, 0, 5);
		if (flags & 32) b.AddTex(5, view1, 0, 5);
		if (flags & 64) b.AddTex(6, view1, 0, 5);
		MockPush(b.nw, b.writes.data());
	}
}

void TestDescriptorPushFastPathAB()
{
	// Verify exact output parity across all flag patterns
	for (uint32_t f = 0; f < 128; ++f)
	{
		s_push_hash = 0; ApplyOld(f, 0x100, 0x200, 0x300); const uint64_t h1 = s_push_hash;
		s_push_hash = 0; ApplyNew(f, 0x100, 0x200, 0x300); const uint64_t h2 = s_push_hash;
		assert(h1 == h2);
	}

	constexpr int kRounds = 5;
	constexpr int kDraws = 1500000;
	std::vector<double> old_ms, new_ms;
	for (int r = 0; r < kRounds; ++r)
	{
		s_push_hash = 0;
		const auto t0 = Clock::now();
		for (int i = 0; i < kDraws; ++i)
		{
			const int m = i & 15;
			const uint32_t f = (m == 0) ? 3u : (m < 4) ? 1u : 0x80u; // UBO-only 75%, TEX-only 19%, multi 6%
			ApplyOld(f, static_cast<uint64_t>(i), 77u, 99u);
		}
		const auto t1 = Clock::now();
		const uint64_t ha = s_push_hash;

		s_push_hash = 0;
		const auto t2 = Clock::now();
		for (int i = 0; i < kDraws; ++i)
		{
			const int m = i & 15;
			const uint32_t f = (m == 0) ? 3u : (m < 4) ? 1u : 0x80u;
			ApplyNew(f, static_cast<uint64_t>(i), 77u, 99u);
		}
		const auto t3 = Clock::now();
		assert(ha == s_push_hash);
		old_ms.push_back(ElapsedMs(t0, t1));
		new_ms.push_back(ElapsedMs(t2, t3));
	}
	const Stats s_old = Summarize(old_ms);
	const Stats s_new = Summarize(new_ms);
	std::printf("[A/B push_desc] old_2k_stack=%.2f ms [%.2f..%.2f] | new_fast=%.2f ms [%.2f..%.2f] (%.2fx)\n",
		s_old.median, s_old.min, s_old.max, s_new.median, s_new.min, s_new.max, s_old.median / s_new.median);
	assert(s_new.median <= s_old.median * 1.05);
}

void TestMtgsRingPrefetchAB()
{
	struct alignas(16) QWord { uint64_t a, b; };
	constexpr uint32_t kRingSize = 1u << 18; // 4 MiB ring (same geometry as MTGS::RingBuffer)
	constexpr uint32_t kMask = kRingSize - 1u;
	std::vector<QWord> ring(kRingSize);
	for (uint32_t i = 0; i < kRingSize; ++i)
		ring[i] = {i * 3ull + 1ull, i ^ 0x55aa55aaull};

	auto run = [&](bool prefetch) -> std::pair<double, uint64_t> {
		uint64_t sum = 0;
		uint32_t pos = 0;
		const auto t0 = Clock::now();
		for (uint32_t step = 0; step < kRingSize * 4u; ++step)
		{
			if (prefetch)
			{
				__builtin_prefetch(&ring[(pos + 4u) & kMask], 0, 3);
				__builtin_prefetch(&ring[(pos + 8u) & kMask], 0, 3);
			}
			const QWord& q = ring[pos];
			sum += q.a ^ q.b;
			pos = (pos + 1u + (q.a & 3u)) & kMask;
		}
		const auto t1 = Clock::now();
		return {ElapsedMs(t0, t1), sum};
	};

	std::vector<double> nopref_ms, pref_ms;
	for (int r = 0; r < 5; ++r)
	{
		const auto [t_a, s_a] = run(false);
		const auto [t_b, s_b] = run(true);
		assert(s_a == s_b);
		nopref_ms.push_back(t_a);
		pref_ms.push_back(t_b);
	}
	const Stats s_np = Summarize(nopref_ms);
	const Stats s_p = Summarize(pref_ms);
	std::printf("[A/B mtgs_ring_walk] nopref=%.2f ms [%.2f..%.2f] | prefetch=%.2f ms [%.2f..%.2f]\n",
		s_np.median, s_np.min, s_np.max, s_p.median, s_p.min, s_p.max);
}
} // namespace

int main()
{
	TestStreamAlignAB();
	TestDescriptorPushFastPathAB();
	TestMtgsRingPrefetchAB();
	std::printf("test_vk_drawpath_ab: PASS\n");
	return 0;
}
