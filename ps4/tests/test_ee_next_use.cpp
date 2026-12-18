// SPDX-License-Identifier: GPL-3.0-or-later
#include "x86/EENextUse.h"

#include <cassert>
#include <cstdio>
#include <random>

// Compare every allocator priority with the original forward search. Reuse
// the same storage across blocks to exercise resets and delay-slot retries.
int main()
{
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
