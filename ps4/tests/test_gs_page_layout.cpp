// SPDX-License-Identifier: GPL-3.0+
#include "pcsx2/GS/Renderers/HW/GSPageLayout.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <vector>

namespace
{
void CheckFullRows(int source, int destination, int height)
{
	const int rows = 512 / source;
	std::array<bool, 512> seen{};
	int count = 0;
	const bool ok = GSPageLayout::Remap(source, destination, height, 0, 0, source * 64, rows * height,
		[&](int x, int y, int dx, int dy, int w, int h) {
			assert((x | dx | w) % 64 == 0 && y % height == 0 && dy % height == 0);
			assert(w > 0 && h == height && x + w <= source * 64 && dx + w <= destination * 64);
			for (int i = 0; i < w; i += 64)
			{
				const int page = (y / height) * source + (x + i) / 64;
				assert(page == (dy / height) * destination + (dx + i) / 64);
				assert(page >= 0 && page < rows * source && !seen[page]);
				seen[page] = true;
				++count;
			}
		});
	assert(ok == (source != destination));
	assert(count == (ok ? rows * source : 0));
}

// An independent pixel-address oracle catches gaps, duplicate writes,
// and using the width of a cropped rectangle instead of the source pitch.
void CheckCropped(int source, int destination, int height)
{
	const int left = 17, top = 3, right = source * 64 - 83, bottom = height * 7 - 1;
	std::vector<bool> pixels(right * bottom);
	int total = 0;
	const bool ok = GSPageLayout::Remap(source, destination, height, left, top, right, bottom,
		[&](int x, int y, int dx, int dy, int w, int h) {
			assert(x >= left && y >= top && x + w <= right && y + h <= bottom);
			assert(dx >= 0 && dy >= 0 && dx + w <= destination * 64);
			for (int i = 0; i < h; ++i)
				for (int j = 0; j < w; ++j)
				{
					const int page = ((y + i) / height) * source + (x + j) / 64;
					assert(dx + j == (page % destination) * 64 + (x + j) % 64);
					assert(dy + i == (page / destination) * height + (y + i) % height);
					const int index = (y + i) * right + x + j;
					assert(!pixels[index]);
					pixels[index] = true;
					++total;
				}
		});
	assert(ok && total == (right - left) * (bottom - top));
}
} // namespace

int main()
{
	for (int height : {32, 64})
	{
		for (int from = 1; from <= 63; ++from)
			for (int to = 1; to <= 63; ++to)
				CheckFullRows(from, to, height);
		CheckCropped(10, 5, height);
		CheckCropped(5, 10, height);
		CheckCropped(9, 7, height);
	}
	const auto invalid = [](auto...) { assert(false); };
	assert(!GSPageLayout::Remap(0, 1, 32, 0, 0, 64, 32, invalid));
	assert(!GSPageLayout::Remap(1, 0, 32, 0, 0, 64, 32, invalid));
	assert(!GSPageLayout::Remap(1, 2, 32, 0, 0, 65, 32, invalid));
	assert(!GSPageLayout::Remap(16, 8, 32, 0, 0, 1024, 1025, invalid));
	assert(!GSPageLayout::Remap(16, 8, 32, 0, 3, 20, 3, invalid));
	std::puts("GS page-layout address and coverage checks: PASS");
}
