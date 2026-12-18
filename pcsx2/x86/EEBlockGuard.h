// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "common/emitter/x86emitter.h"
#include "common/emitter/internal.h"
#include <cstring>

namespace R5900::Dynarec
{
// Manual EE RAM protection. The immutable reference and cold discard stub
// grow down from the top of the same cache as the translated block. Never
// compare against recRAMCopy, which overlapping compilations can overwrite.
namespace EEBlockGuard
{
	using namespace x86Emitter;
	// Short checks cost less as scalar immediates. Bound the unroll and
	// preserve the old path for unusually long or page-spanning blocks.
	constexpr u32 MinBytes = 32;
	constexpr u32 MaxBytes = 512;

	inline bool Emit(const void* live, u32 bytes, u32 pc, const void* discard, u8*& top, size_t reserve)
	{
		// A final single word fits in a CMP immediate, saving a literal and a vector.
		const bool word_tail = (bytes & 15) == 4;
		const u32 vectors = (bytes + (word_tail ? 0 : 15)) / 16;
		const u32 space = 16 + vectors * 16;
		if (bytes < MinBytes || bytes > MaxBytes || bytes % 4 || (pc & 4095u) + bytes > 4096 ||
			top - xGetPtr() < static_cast<sptr>(reserve + space))
			return false;

		pxAssert((reinterpret_cast<uptr>(top) & 15) == 0);
		u8* const begin = xGetPtr();
		top -= space;
		xSetPtr(top);
		xMOV(arg1regd, pc);
		xMOV(arg2regd, bytes / 4);
		xJMP(discard);
		pxAssertRel(xGetPtr() <= top + 16, "EE discard stub exceeded reserved space");
		xSetPtr(begin);

		xMOV64(rax, reinterpret_cast<sptr>(live));
		if (word_tail)
		{
			s32 word;
			std::memcpy(&word, static_cast<const u8*>(live) + bytes - 4, 4);
			xCMP(ptr32[rax + (bytes - 4)], word);
			xJNE(top);
		}
		for (u32 offset = 0; offset < vectors * 16; offset += 16)
		{
			// Cover an incomplete tail by overlapping the previous vector.
			// Never read outside the guarded bytes, even at a page edge.
			const u32 pos = offset + 16 <= bytes ? offset : bytes - 16;
			u8* const reference = top + 16 + offset;
			std::memcpy(reference, static_cast<const u8*>(live) + pos, 16);
			const auto dst = offset ? xmm1 : xmm0;
			// Fixed 128-bit encodings save prefix bytes even when the rest
			// of the JIT uses VEX. Do not change the shared use_avx flag.
			xOpWrite0F(0, 0x10, dst, ptr128[rax + pos]); // MOVUPS
			xOpWrite0F(0, 0x57, dst, ptr128[reference]); // XORPS
			if (offset)
				xOpWrite0F(0, 0x56, xmm0, dst); // ORPS
		}
		xOpWrite0F(0x66, 0x1738, xmm0, xmm0); // PTEST
		xJNZ(top);
		return true;
	}
}
}
