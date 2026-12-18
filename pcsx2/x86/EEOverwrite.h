// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "x86/iCore.h"

// One instance per block. Visit contiguous EEINST records backwards, after
// copying each record to its predecessor. Never propagate the annotations.
class EEOverwrite
{
public:
	// RCX, RDX and RDI. Keep RAX reserved for moves and immediates.
	static constexpr int ScratchRegisters[] = {1, 2, 7};
	static constexpr unsigned MinRun = 12;

	void Analyze(u32 code, EEINST& inst)
	{
		inst.discardOnRename = RenameSource(code);
		inst.shiftNonnegative = false;
		// ANDI followed immediately by SLL on the masked value. A 32-bit
		// shift already zeroes the high word if bit 31 is provably clear.
		if (m_next && (code >> 26) == 12 && (m_nextCode & 0xfc00003f) == 0 &&
			((code ^ m_nextCode) & 0x001f0000) == 0)
		{
			const unsigned shift = (m_nextCode >> 6) & 31;
			m_next->shiftNonnegative = shift && (((code & 0xffffu) << shift) & 0x80000000u) == 0;
		}
		m_nextCode = code;
		m_next = &inst;

		// Only register ALU emitters with no helper calls or implicit use of
		// the borrowed registers qualify. End the loan before the next opcode.
		const unsigned fn = code & 63;
		const bool eligible = (code >> 26) == 0 &&
			(fn == 33 || fn == 35 || (fn >= 36 && fn <= 39) || fn == 45 || fn == 47);
		m_run = eligible ? m_run + 1 : 0;
		inst.borrowScratch = (m_run >= MinRun);
		inst.releaseScratch = false;
		if (m_run == MinRun)
		{
			// Amortize the final writebacks over a long enough run.
			for (unsigned i = 1; i < MinRun; i++)
				m_next[i].borrowScratch = true;
			m_next[MinRun - 1].releaseScratch = true;
		}
	}

private:
	// Only a guaranteed overwrite before any further read or observable
	// boundary can suppress the low 64-bit writeback on register rename.
	u8 RenameSource(u32 code)
	{
		const unsigned rs = (code >> 21) & 31;
		const unsigned rt = (code >> 16) & 31;
		const unsigned rd = (code >> 11) & 31;
		switch (code >> 26)
		{
			case 0:
				switch (code & 63)
				{
					case 0: case 2: case 3: // SLL, SRL, SRA
						return Visit(rd, rt, 0);
					case 33: case 35: case 45: case 47: // ADDU, SUBU, DADDU, DSUBU
					case 36: case 37: case 38: case 39: // AND, OR, XOR, NOR
					case 42: case 43: // SLT, SLTU
						return Visit(rd, rs, rt);
				}
				break;
			case 9: case 25: // ADDIU, DADDIU
			case 10: case 11: // SLTI, SLTIU
			case 12: case 13: case 14: // ANDI, ORI, XORI
				return Visit(rt, rs, 0);
			case 15: // LUI
				return Visit(rt, 0, 0);
		}
		m_overwritten = 0;
		return 0;
	}

	u8 Visit(unsigned dest, unsigned src, unsigned other)
	{
		const bool discard = (m_overwritten & (1u << src)) != 0;
		m_overwritten = (m_overwritten | (1u << dest)) & ~((1u << src) | (1u << other));
		return discard ? src : 0;
	}

	u32 m_overwritten = 0;
	unsigned m_run = 0;
	EEINST* m_next = nullptr;
	u32 m_nextCode = 0;
};
