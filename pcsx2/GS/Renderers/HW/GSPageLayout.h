// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+
#pragma once

#include <algorithm>

namespace GSPageLayout
{
// GS framebuffer pitches are in 64-pixel pages. Reinterpret the same
// physical page numbers with a different row stride, without sampling
// outside the valid rectangle. Coalesce adjacent pages in both layouts.
template <typename Emit>
bool Remap(int old_pitch, int new_pitch, int page_height, int left, int top, int right, int bottom, Emit emit)
{
	if (old_pitch <= 0 || old_pitch > 63 || new_pitch <= 0 || new_pitch > 63 || old_pitch == new_pitch ||
		(page_height != 32 && page_height != 64) || left < 0 || top < 0 || right <= left || bottom <= top ||
		right > old_pitch * 64 || bottom > 512 * page_height)
		return false;

	// 4 MiB of GS RAM holds 512 distinct 8 KiB pages. Don't allocate a
	// second copy of an aliased layout spanning more than one full wrap.
	const int last_page = ((bottom - 1) / page_height) * old_pitch + (right - 1) / 64;
	if (last_page >= 512)
		return false;

	for (int y = top; y < bottom;)
	{
		const int height = std::min(bottom - y, page_height - y % page_height);
		for (int x = left; x < right;)
		{
			const int page = (y / page_height) * old_pitch + x / 64;
			const int dx = (page % new_pitch) * 64 + x % 64;
			const int dy = (page / new_pitch) * page_height + y % page_height;
			const int width = std::min(right - x, new_pitch * 64 - dx);
			emit(x, y, dx, dy, width, height);
			x += width;
		}
		y += height;
	}
	return true;
}
} // namespace GSPageLayout
