// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "common/emitter/x86emitter.h"
#include <bit>

// EE integer lowerings. RAX, RCX and RDX are reserved scratch in the EE allocator.
namespace R5900::Dynarec::Integer
{
	using namespace x86Emitter;

	template <typename Reg>
	inline void AddImmediate(Reg dst, Reg src, s32 value)
	{
		// xLEA needs preserve_flags to force the single-instruction form.
		// A nonzero displacement makes RBP/R13 safe.
		if (dst != src && value)
			xLEA(dst, ptr[xAddressReg(src.GetId()) + value], true);
		else
		{
			xMOV(dst, src);
			if (value)
				xADD(dst, value);
		}
	}

	template <typename Reg>
	inline void AddRegisters(Reg dst, Reg a, Reg b)
	{
		if (dst == a)
			xADD(dst, b);
		else if (dst == b)
			xADD(dst, a);
		else
			xLEA(dst, ptr[xAddressReg(a.GetId()) + xAddressReg(b.GetId())], true);
	}

	inline void MaskWord(xRegister32 dst, xRegister32 src, u32 mask)
	{
		if (mask == 0xff)
			xMOVZX(dst, xRegister8(src));
		else if (mask == 0xffff)
			xMOVZX(dst, xRegister16(src));
		else
		{
			xMOV(dst, src);
			xAND(dst, static_cast<s32>(mask));
		}
	}

	// The LUT is already biased by its page index. RDX must be zero-extended.
	inline void DispatchFromEDX(void* lut)
	{
		xMOV(eax, edx);
		xSHR(eax, 16);
		xMOV(rcx, ptrNative[xComplexAddress(rcx, lut, rax * wordsize)]);
		xJMP(ptrNative[rdx * (wordsize / 4) + rcx]);
	}

	// Pack each half separately. Extending a negative quotient to u64
	// before the OR would overwrite the remainder with all ones.
	inline u64 FoldDivide(u32 n, u32 d, bool sign)
	{
		const s64 a = sign ? s64(s32(n)) : s64(n);
		const s64 b = sign ? s64(s32(d)) : s64(d);
		const u32 q = b ? u32(a / b) : (a < 0 ? 1u : ~0u);
		const u32 r = b ? u32(a % b) : n;
		return (u64(r) << 32) | q;
	}

	// EAX is the dividend on entry, EDX:EAX the remainder and quotient on exit.
	// Preserve the original HILO writeback, including sign extension on DIVU.
	inline void DivideConstant(u32 divisor, bool sign)
	{
		const bool negative = sign && (divisor >> 31);
		const u32 d = negative ? 0u - divisor : divisor;
		if (d == 0)
		{
			xMOV(edx, eax);
			if (sign)
			{
				xSAR(eax, 31);
				xSHL(eax, 1);
				xNOT(eax);
			}
			else
				xMOV(eax, -1);
			return;
		}

		const unsigned shift = 31 - std::countl_zero(d);
		if (d == 1)
			xXOR(edx, edx); // NEG below wraps INT_MIN / -1 as required.
		else if (std::has_single_bit(d))
		{
			if (sign)
			{
				// Bias negatives before shifting so the quotient rounds toward zero.
				xCDQ();
				xSHR(edx, 32 - shift);
				xADD(eax, edx);
				xMOV(ecx, eax);
				xSAR(eax, shift);
				xAND(ecx, d - 1);
				xSUB(ecx, edx);
				xMOV(edx, ecx);
			}
			else
			{
				xMOV(edx, eax);
				xAND(edx, d - 1);
				xSHR(eax, shift);
			}
		}
		else
		{
			// With S = 2^(32+shift), ceil(S/d) gives an error below 1/d
			// for signed inputs. For large unsigned inputs where this fails,
			// use floor(S/d) * (n+1). Its discarded remainder is <= 2^shift,
			// so the product lies between n*S/d and (n+1)*S/d (exclusive).
			const u64 scale = u64{1} << (32 + shift);
			const u64 m = (scale + d - 1) / d;
			const bool round_down = !sign && m * d - scale >= (u64{1} << shift);
			if (sign)
				xMOVSX(rdx, eax);
			else
				xMOV(edx, eax);
			xMOV(eax, static_cast<u32>(m - round_down));
			if (round_down)
			{
				xLEA(rcx, ptr[rdx + 1], true); // UINT_MAX + 1 needs 33 bits.
				xMUL(rax, rcx);
			}
			else
				xMUL(rax, rdx);
			if (sign)
			{
				xSAR(rax, 32 + shift);
				xMOV(ecx, edx);
				xSHR(ecx, 31);
				xADD(eax, ecx);
			}
			else
				xSHR(rax, 32 + shift);
			xMUL(ecx, eax, static_cast<s32>(0u - d));
			xADD(edx, ecx);
		}
		if (negative)
			xNEG(eax);
	}
}
