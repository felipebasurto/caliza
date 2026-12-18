// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "common/emitter/x86emitter.h"

namespace R3000A::Dynarec
{
// The C callbacks take unsigned values. Pass only the requested bits,
// including when the low byte lives in SIL or BPL (REX required).
inline void EmitStoreValue(int bits, int rt, const u32* value)
{
	using namespace x86Emitter;
	if (rt >= 0)
	{
		const xRegister32 source(rt);
		if (bits == 8)
			xMOVZX(arg2regd, xRegister8(source));
		else if (bits == 16)
			xMOVZX(arg2regd, xRegister16(source));
		else
			xMOV(arg2regd, source);
	}
	else
	{
		if (bits == 8)
			xMOVZX(arg2regd, ptr8[value]);
		else if (bits == 16)
			xMOVZX(arg2regd, ptr16[value]);
		else
			xMOV(arg2regd, ptr32[value]);
	}
}
}
