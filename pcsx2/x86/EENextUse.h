// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "x86/iCore.h"
#include <cstring>

// The operand lists are immutable after backpropagation and COP2 passes.
// Each new block must reset this cache, even when reusing the same storage.

class EENextUse
{
public:
	void Reset()
	{
		m_end = nullptr;
	}

	void Update(EEINST* current, u32 remaining)
	{
		// Very short searches cost less than initializing and probing the cache.
		if (remaining <= 8)
		{
			for (auto& h : x86regs)
				UpdateRegister<false>(h, current, remaining);
			for (auto& h : xmmregs)
				UpdateRegister<false>(h, current, remaining);
			return;
		}

		if (current + remaining != m_end || remaining > m_previous)
		{
			m_end = current + remaining;
			std::memset(m_next, 0xff, sizeof(m_next));
		}
		m_previous = remaining;

		for (auto& h : x86regs)
			UpdateRegister<true>(h, current, remaining);
		for (auto& h : xmmregs)
			UpdateRegister<true>(h, current, remaining);
	}

private:
	// Count backwards from the end of the search window. Zero is a known
	// miss, UINT_MAX an unknown entry. Expire a hit once we pass it.
	u32 Distance(EEINST* current, u32 remaining, u8 type, u8 reg)
	{
		if (type != X86TYPE_GPR || reg >= std::size(m_next))
			return _recIsRegReadOrWritten(current, remaining, type, reg);

		u32& next = m_next[reg];
		if (next > remaining)
		{
			const u32 distance = _recIsRegReadOrWritten(current, remaining, type, reg);
			next = distance ? remaining + 1 - distance : 0;
			return distance;
		}
		return next ? remaining + 1 - next : 0;
	}

	template <bool cached, typename Register>
	void UpdateRegister(Register& h, EEINST* current, u32 remaining)
	{
		if (h.inuse)
		{
			const u32 count = cached ? Distance(current, remaining, h.type, h.reg) :
				_recIsRegReadOrWritten(current, remaining, h.type, h.reg);
			h.counter = count ? 1000 - count : 0;
		}
	}

	EEINST* m_end = nullptr;
	u32 m_previous = 0;
	u32 m_next[34];
};
