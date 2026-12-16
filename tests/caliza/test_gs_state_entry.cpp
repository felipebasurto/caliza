// SPDX-License-Identifier: GPL-3.0-or-later
#include "pcsx2/GS/GSStateEntry.h"
#include <cassert>

static int FormatSize(int version)
{
	assert(version == 8 || version == 9);
	return version == 8 ? 4194752 : 4194813;
}

int main()
{
	std::FILE* fp = std::tmpfile();
	assert(fp);
	const std::uint32_t headers[] = {0, 8, 9, 10};
	assert(std::fwrite(headers, sizeof(headers), 1, fp) == 1);
	using GSStateEntry::CheckedSize;
	assert(CheckedSize(fp, 4, FormatSize(8), FormatSize) == FormatSize(8));
	assert(CheckedSize(fp, 8, FormatSize(9), FormatSize) == FormatSize(9));
	assert(!CheckedSize(fp, 8, FormatSize(8), FormatSize));
	assert(!CheckedSize(fp, 4, FormatSize(9), FormatSize));
	assert(!CheckedSize(fp, 4, 3, FormatSize));
	assert(!CheckedSize(fp, 12, FormatSize(9), FormatSize));
	assert(!CheckedSize(fp, 16, FormatSize(9), FormatSize));
	assert(!CheckedSize(fp, UINT64_MAX, FormatSize(8), FormatSize));
	std::fclose(fp);
}
