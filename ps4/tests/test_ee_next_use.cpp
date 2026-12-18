// SPDX-License-Identifier: GPL-3.0-or-later
#include "x86/EENextUse.h"
#include "x86/EEOverwrite.h"

#include <cassert>
#include <cstdio>
#include <random>

static void testIntegerAnalysis()
{
	constexpr auto alu = [](u32 rd, u32 rs, u32 rt, u32 fn = 33) {
		return (rs << 21) | (rt << 16) | (rd << 11) | fn;
	};
	constexpr u32 read = alu(2, 31, 3);
	constexpr u32 kill = alu(31, 4, 5);
	constexpr u32 reuse = alu(6, 7, 31);
	constexpr u32 addiu = (9u << 26) | (5u << 21) | (31u << 16);
	constexpr u32 barriers[] = {
		35u << 26, 43u << 26, 4u << 26, 2u << 26, 18u << 26, 8u << 26,
		alu(31, 4, 5, 10), alu(31, 4, 5, 11), alu(31, 4, 5, 32), 12, 13,
	};
	constexpr unsigned n = EEOverwrite::MinRun;
	EEINST info[2 * n + 2]{};
	auto analyze = [&](std::initializer_list<u32> words) {
		EEOverwrite pass;
		auto* end = info + words.size();
		for (auto it = words.end(); it != words.begin();)
			pass.Analyze(*--it, *--end);
	};
	analyze({read, kill});
	assert(info[0].discardOnRename == 31);
	analyze({read, addiu});
	assert(info[0].discardOnRename == 31);
	analyze({read, reuse, kill});
	assert(info[0].discardOnRename == 0);
	analyze({read, alu(31, 31, 3)});
	assert(info[0].discardOnRename == 0);
	analyze({read});
	assert(info[0].discardOnRename == 0);

	for (u32 barrier : barriers)
	{
		analyze({read, barrier, kill});
		assert(info[0].discardOnRename == 0);
		EEOverwrite pass;
		for (unsigned i = 2 * n; i-- > 0;)
			pass.Analyze(i == n ? barrier : read, info[i]);
		for (unsigned i = 0; i < 2 * n; i++)
		{
			assert(info[i].borrowScratch == (i < n));
			assert(info[i].releaseScratch == (i == n - 1));
		}
	}
	for (unsigned length : {n - 1, n, n + 1, 2 * n})
	{
		EEOverwrite pass;
		for (unsigned i = length; i-- > 0;)
			pass.Analyze(read, info[i]);
		for (unsigned i = 0; i < length; i++)
		{
			assert(info[i].borrowScratch == (length >= n));
			assert(info[i].releaseScratch == (length >= n && i + 1 == length));
		}
	}

	constexpr u32 andi = (12u << 26) | (3u << 21) | (2u << 16);
	for (u32 sa = 0; sa < 32; sa++)
	{
		const u32 sll = (2u << 16) | (5u << 11) | (sa << 6);
		for (u32 mask = 0; mask <= 0xffff; mask++)
		{
			analyze({andi | mask, sll});
			const bool safe = sa != 0 && !(mask & (1u << (31 - sa)));
			assert(info[1].shiftNonnegative == safe);
		}
		analyze({andi | 1, sll ^ (1u << 16)});
		assert(!info[1].shiftNonnegative);
		analyze({andi | 1, read, sll});
		assert(!info[2].shiftNonnegative);
	}
	std::puts("EE overwrite barriers, scratch lifetime and 2097152 ANDI/SLL pairs passed");
}

// Compare every allocator priority with the original forward search. Reuse
// the same storage across blocks to exercise resets and delay-slot retries.
int main()
{
	testIntegerAnalysis();
	std::mt19937 rng(0x711ca);
	EEINST block[130]{};
	EENextUse cache;
	unsigned checks = 0;
	for (unsigned pass = 0; pass < 128; pass++)
	{
		for (auto& inst : block)
		{
			for (unsigned i = 0; i < std::size(inst.readType); i++)
			{
				inst.readType[i] = rng() % 3 ? X86TYPE_GPR : XMMTYPE_FPREG;
				inst.readReg[i] = rng() % 34;
			}
			for (unsigned i = 0; i < std::size(inst.writeType); i++)
			{
				inst.writeType[i] = rng() % 3 ? X86TYPE_GPR : XMMTYPE_FPREG;
				inst.writeReg[i] = rng() % 34;
			}
		}

		cache.Reset();
		auto check = [&](unsigned start, unsigned end) {
			auto assign = [&](auto& regs) {
				for (auto& h : regs)
				{
					h.inuse = rng() % 8 != 0;
					h.type = rng() % 4 ? X86TYPE_GPR : XMMTYPE_FPREG;
					h.reg = rng() % 35;
					h.counter = 0xbeef;
				}
			};
			assign(x86regs);
			assign(xmmregs);
			cache.Update(block + start, end - start);
			auto verify = [&](const auto& regs) {
				for (const auto& h : regs)
				{
					const u32 distance = _recIsRegReadOrWritten(block + start, end - start, h.type, h.reg);
					assert(h.counter == (!h.inuse ? 0xbeef : distance ? 1000 - distance : 0));
					checks++;
				}
			};
			verify(x86regs);
			verify(xmmregs);
		};
		for (unsigned pos = 0; pos < 128; ++pos)
		{
			check(pos, 128);
			if (pos % 11 == 0)
			{
				check(pos + 1, 128);
				check(pos, 128);
				check(pos + 1, 129);
				check(pos, 128);
			}
		}
	}
	std::printf("EE next-use counters matched %u forward searches\n", checks);
}
