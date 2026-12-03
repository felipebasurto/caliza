// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

// PS5 port (vk-285-98): inline copy and equality helpers for the blocks the EE and VU threads move
// per VU1 program (VIF1 unpack data, VU1 micro/data uploads, GIF packet data). The system libc
// memcpy/bcmp lives in another PRX module, so each call is a far jump that misses ITLB/L1I.
// Uses 128-bit SSE2 loads/stores (native 1-uop width on AMD Jaguar without dirtying upper YMM
// halves) and covers full VU1 micro/data memory sizes (up to 16 KiB).

#include "common/Pcsx2Defs.h"

#include <cstring>
#include <immintrin.h>

static __fi void OrbisCopy(void* dst, const void* src, size_t n)
{
	if (n > 16384)
	{
		std::memcpy(dst, src, n);
		return;
	}
	u8* d = static_cast<u8*>(dst);
	const u8* s = static_cast<const u8*>(src);
	while (n >= 64)
	{
		const __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s));
		const __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 16));
		const __m128i v2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 32));
		const __m128i v3 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 48));
		_mm_storeu_si128(reinterpret_cast<__m128i*>(d), v0);
		_mm_storeu_si128(reinterpret_cast<__m128i*>(d + 16), v1);
		_mm_storeu_si128(reinterpret_cast<__m128i*>(d + 32), v2);
		_mm_storeu_si128(reinterpret_cast<__m128i*>(d + 48), v3);
		d += 64;
		s += 64;
		n -= 64;
	}
	while (n >= 16)
	{
		_mm_storeu_si128(reinterpret_cast<__m128i*>(d), _mm_loadu_si128(reinterpret_cast<const __m128i*>(s)));
		d += 16;
		s += 16;
		n -= 16;
	}
	if (n >= 8)
	{
		u64 v;
		std::memcpy(&v, s, 8);
		std::memcpy(d, &v, 8);
		d += 8;
		s += 8;
		n -= 8;
	}
	if (n >= 4)
	{
		u32 v;
		std::memcpy(&v, s, 4);
		std::memcpy(d, &v, 4);
		d += 4;
		s += 4;
		n -= 4;
	}
	switch (n)
	{
		case 3:
			d[2] = s[2];
			[[fallthrough]];
		case 2:
			d[1] = s[1];
			[[fallthrough]];
		case 1:
			d[0] = s[0];
			break;
		default:
			break;
	}
}

static __fi bool OrbisMemEq(const void* a, const void* b, size_t n)
{
	if (n > 16384)
		return std::memcmp(a, b, n) == 0;
	const u8* p = static_cast<const u8*>(a);
	const u8* q = static_cast<const u8*>(b);
	while (n >= 64)
	{
		const __m128i c0 = _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)),
			_mm_loadu_si128(reinterpret_cast<const __m128i*>(q)));
		const __m128i c1 = _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 16)),
			_mm_loadu_si128(reinterpret_cast<const __m128i*>(q + 16)));
		const __m128i c2 = _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 32)),
			_mm_loadu_si128(reinterpret_cast<const __m128i*>(q + 32)));
		const __m128i c3 = _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 48)),
			_mm_loadu_si128(reinterpret_cast<const __m128i*>(q + 48)));
		if (_mm_movemask_epi8(_mm_and_si128(_mm_and_si128(c0, c1), _mm_and_si128(c2, c3))) != 0xFFFF)
			return false;
		p += 64;
		q += 64;
		n -= 64;
	}
	while (n >= 16)
	{
		const __m128i c = _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)),
			_mm_loadu_si128(reinterpret_cast<const __m128i*>(q)));
		if (_mm_movemask_epi8(c) != 0xFFFF)
			return false;
		p += 16;
		q += 16;
		n -= 16;
	}
	if (n >= 8)
	{
		u64 va, vb;
		std::memcpy(&va, p, 8);
		std::memcpy(&vb, q, 8);
		if (va != vb)
			return false;
		p += 8;
		q += 8;
		n -= 8;
	}
	if (n >= 4)
	{
		u32 va, vb;
		std::memcpy(&va, p, 4);
		std::memcpy(&vb, q, 4);
		if (va != vb)
			return false;
		p += 4;
		q += 4;
		n -= 4;
	}
	while (n > 0)
	{
		if (*p++ != *q++)
			return false;
		n--;
	}
	return true;
}
