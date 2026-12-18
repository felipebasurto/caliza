// SPDX-License-Identifier: GPL-3.0-or-later
#include "pcsx2/x86/EEBlockGuard.h"
#include <tuple>

namespace
{
namespace EEBlockGuard = R5900::Dynarec::EEBlockGuard;
using GuardFunction = u64 (*)();

static void testBlockGuards()
{
	CodeRegion code;
	if (!code.init(2 << 20))
		std::abort();
	xSetPtr(code.ptr);
	u8* top = code.ptr + code.size;
	xSetTextPtr(nullptr);
	auto discard = xGetPtr();
	xMOV(eax, arg1regd);
	xSHL(arg2reg, 32);
	xOR(rax, arg2reg);
	xRET();
	const size_t page = sysconf(_SC_PAGESIZE);
	auto* mem = static_cast<u8*>(mmap(nullptr, page * 3, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0));
	if (mem == MAP_FAILED || mprotect(mem + page, page, PROT_READ | PROT_WRITE))
		std::abort();
	std::mt19937 rng(44);
	for (size_t i = page; i < page * 2; ++i)
		mem[i] = rng();
	// Invalid sizes, page crossings and cache pressure must leave both cursors intact.
	auto* checkpoint = xGetPtr();
	auto* original_top = top;
	for (u32 len : {0u, 1u, 3u, 33u, 516u})
		assert(!EEBlockGuard::Emit(mem + page, len, 0x4000, discard, top, 65536));
	assert(!EEBlockGuard::Emit(mem + page, 32, 0x4ff0, discard, top, 65536));
	assert(!EEBlockGuard::Emit(mem + page, 8, 0x4ffc, discard, top, 65536));
	assert(!EEBlockGuard::Emit(mem + page, 32, 0x4000, discard, top, top - checkpoint - 47));
	assert(xGetPtr() == checkpoint && top == original_top);
	const bool previous = x86Emitter::use_avx;
	EEBlockGuard::DiscardStubs stubs;
	sptr first_size = 0;
	for (const bool avx : {false, true})
	{
		x86Emitter::use_avx = avx;
		const u8* begin = xGetPtr();
		for (u32 size = EEBlockGuard::MinBytes; size <= EEBlockGuard::MaxBytes; size += 4)
		{
			for (u32 offset : {0u, 4u, 8u, 12u, u32(page - size)})
			{
				u8* live = mem + page + offset;
				const u32 pc = 0x184000 + offset;
				[[maybe_unused]] auto entry = reinterpret_cast<GuardFunction>(xGetPtr());
				if (!EEBlockGuard::Emit(live, size, pc, discard, top, 65536, &stubs))
					std::abort();
				xXOR(eax, eax);
				xRET();

				assert(xGetPtr() < top);
#ifdef __x86_64__
				const u64 expected = pc | (u64(size / 4) << 32);
				assert(entry() == 0);
				for (u32 bit = 0; bit < size * 8; ++bit)
				{
					live[bit / 8] ^= 1u << (bit % 8);
					assert(entry() == expected);
					live[bit / 8] ^= 1u << (bit % 8);
				}
				live[0] ^= 128;
				live[size - 1] ^= 128;
				assert(entry() == expected);
				live[0] ^= 128;
				live[size - 1] ^= 128;
				assert(entry() == 0);
#endif
			}
		}
		assert(x86Emitter::use_avx == avx);
		if (!avx)
			first_size = xGetPtr() - begin;
		else
			assert(xGetPtr() - begin == first_size);
	}
	// Only the mismatch stub may be shared. A new generation needs a new
	// stub even if it reuses the same addresses. Check modulo-32 PC recovery.
	for (unsigned pass = 0; pass < 2; ++pass)
	{
		stubs = {};
		auto* before = top;
		for (u32 offset : {0u, 4u, 8u})
		{
			const u32 pc = 0xfffffff8u + offset;
			[[maybe_unused]] auto entry = reinterpret_cast<GuardFunction>(xGetPtr());
			auto* data = mem + page + offset;
			if (!EEBlockGuard::Emit(data, 4, pc, discard, top, 65536, &stubs))
				std::abort();
			assert(top == before - 16);
			xXOR(eax, eax);
			xRET();
#ifdef __x86_64__
			assert(entry() == 0);
			*data ^= 1;
			assert(entry() == ((1ULL << 32) | pc));
			*data ^= 1;
#endif
		}
	}
	// Two versions of overlapping code must never share mutable references.
	u8* live = mem + page;
	for (unsigned pass = 0; pass < 2; ++pass)
	{
		auto* start = xGetPtr();
		u8* end = top;
		stubs = {};
		auto compile = [&](u32 pc) {
			auto fn = reinterpret_cast<GuardFunction>(xGetPtr());
			if (!EEBlockGuard::Emit(live, 36, pc, discard, top, 65536, &stubs))
				std::abort();
			xXOR(eax, eax);
			xRET();
			return fn;
		};
		[[maybe_unused]] auto first = compile(0x8000);
		live[17] ^= 0x80;
		[[maybe_unused]] auto second = compile(0x9000);
#ifdef __x86_64__
		assert(first() == ((9ULL << 32) | 0x8000) && second() == 0);
#endif
		live[17] ^= 0x80;
#ifdef __x86_64__
		assert(first() == 0 && second() == ((9ULL << 32) | 0x9000));
#endif
		xSetPtr(start);
		top = end;
	}
	x86Emitter::use_avx = previous;
	munmap(mem, page * 3);
}
#ifdef __x86_64__
// Scalar prologue used through a3a998e.
static void oldGuard(const u8* live, u32 bytes, u32 pc, const void* discard)
{
	xMOV(arg1regd, pc);
	xMOV(arg2regd, bytes / 4);
	xMOV64(rax, reinterpret_cast<sptr>(live));
	if (bytes == 4)
	{
		u32 word;
		std::memcpy(&word, live, 4);
		xCMP(ptr32[rax], word);
		xJNE(discard);
		return;
	}
	u32 i = 0;
	for (; i + 8 <= bytes; i += 8)
	{
		u64 word;
		std::memcpy(&word, live + i, 8);
		auto out = i ? r11 : r10;
		xMOV64(out, word);
		xXOR(out, ptr64[rax + i]);
		if (i)
			xOR(r10, r11);
	}
	if (i < bytes)
	{
		u32 word;
		std::memcpy(&word, live + i, 4);
		xMOV(r11d, ptr32[rax + i]);
		xXOR(r11d, word);
		xOR(r10, r11);
	}
	xJNZ(discard);
}

static void benchGuards(const std::vector<u32>& words, bool avx)
{
	CodeRegion code;
	const bool previous = x86Emitter::use_avx;
	x86Emitter::use_avx = avx;
	if (!code.init(4 << 20))
		std::abort();
	xSetTextPtr(nullptr);
	// Static span sample, through a branch and its delay slot or a page edge.
	// Input words are data only. Neither paths nor guest instructions execute.
	std::vector<std::pair<u32, u32>> spans;
	for (u32 start = 0, i = 0; i + 1 < words.size() && spans.size() < 256; ++i)
	{
		const u32 op = words[i] >> 26, fn = words[i] & 63;
		if ((op >= 1 && op <= 7) || (op >= 20 && op <= 23) || (op == 0 && (fn == 8 || fn == 9)))
			++i;
		else if ((i & 1023) != 1023)
			continue;
		const u32 bytes = (i + 1 - start) * 4;
		if (bytes >= EEBlockGuard::MinBytes && bytes <= EEBlockGuard::MaxBytes && (start & 1023) * 4 + bytes <= 4096)
			spans.emplace_back(start * 4, bytes);
		start = i + 1;
	}
	for (unsigned width : {4, 8, 12, 16, 20, 24, 28, 32, 36, 48, 64, 128, 256, 512, 0})
	{
		xSetPtr(code.ptr);
		auto discard = xGetPtr();
		xMOV(eax, -1);
		xRET();
		const unsigned blocks = width ? 256 : static_cast<unsigned>(spans.size());
		if (!blocks)
			continue;
		auto emit = [&](bool fast) {
			EEBlockGuard::DiscardStubs stubs;
			xAlignPtr(64);
			auto start = xGetPtr();
			u8* top = code.ptr + code.size;
			size_t hot = 0;
			for (unsigned i = 0; i < blocks; ++i)
			{
				const u32 size = width ? width : spans[i].second;
				const u32 offset = width ? (i * size) % (words.size() * 4 - size + 4) : spans[i].first;
				const u32 pc = 0x100000 + (width ? (i * size) % 2048 : offset);
				const u8* live = reinterpret_cast<const u8*>(words.data()) + offset;
				auto begin = xGetPtr();
				if (fast)
				{
					if (!EEBlockGuard::Emit(live, size, pc, discard, top, 65536, &stubs))
						std::abort();
				}
				else
					oldGuard(live, size, pc, discard);
				hot += xGetPtr() - begin;
				xForwardJump32 next;
				next.SetTarget();
			}
			xMOV(eax, blocks);
			xRET();
			assert(xGetPtr() < top);
			return std::tuple{reinterpret_cast<GuardFunction>(start), hot, xGetPtr() - start + (code.ptr + code.size - top)};
		};
		const auto [a, ha, ta] = emit(false);
		const auto [b, hb, tb] = emit(true);
		double times[2][11]{};
		for (int round = -1; round < 11; ++round)
			for (int j = 0; j < 2; ++j)
			{
				const int k = (round + j + 1) % 2;
				auto fn = k ? b : a;
				const auto t = std::chrono::steady_clock::now();
				u64 sum = 0;
				const unsigned runs = 32768 / (width ? std::max(1u, width / 16) : 3);
				for (unsigned i = 0; i < runs; ++i)
					sum += fn();
				const auto elapsed = std::chrono::steady_clock::now() - t;
				assert(sum == u64(blocks) * runs);
				if (round >= 0)
					times[k][round] = std::chrono::duration<double, std::milli>(elapsed).count();
			}
		for (auto& row : times)
			std::sort(std::begin(row), std::end(row));
		std::printf("%s mode, fixed SSE guard %s (%u blocks) hot %zu -> %zu total %td -> %td median ms %.3f -> %.3f\n",
			avx ? "AVX" : "SSE", width ? std::to_string(width).c_str() : "mix", blocks, ha, hb, ta, tb, times[0][5], times[1][5]);
		std::fflush(stdout);
	}
	x86Emitter::use_avx = previous;
}
#endif
}
