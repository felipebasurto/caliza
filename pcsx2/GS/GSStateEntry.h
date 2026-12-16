// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <climits>
#include <cstdint>
#include <cstdio>

namespace GSStateEntry
{
// Read the stored format before PreLoadPrep changes the live VM. paraLLEl-GS
// writes v8 and the hardware renderer writes v9, with extra transfer fields.
inline int CheckedSize(std::FILE* file, std::uint64_t offset, std::uint64_t bytes, int (*size_for)(int))
{
	std::uint32_t version;
	if (bytes < sizeof(version) || offset > static_cast<std::uint64_t>(LONG_MAX) ||
		std::fseek(file, static_cast<long>(offset), SEEK_SET) != 0 ||
		std::fread(&version, sizeof(version), 1, file) != 1 || (version != 8 && version != 9))
		return 0;
	const int expected = size_for(static_cast<int>(version));
	return expected > 0 && bytes == static_cast<std::uint64_t>(expected) ? expected : 0;
}
}
