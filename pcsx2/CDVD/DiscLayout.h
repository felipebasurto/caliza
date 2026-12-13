// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <charconv>
#include <cstdint>
#include <cstring>
#include <string_view>

// Shared by the portable scanner, the compressed-image inspector and the VM.
// A CHD unit can have a larger stride than the sector it contains.
namespace DiscLayout
{
struct Layout
{
	uint32_t block = 2048;   // bytes supplied by the image reader
	uint32_t payload = 0;    // start of ISO data within those bytes
	uint32_t prefix = 0;     // bytes before logical sector zero
	uint32_t primary = 16;   // ISO9660 primary volume descriptor LSN
	bool cooked_mode1 = false;

	uint64_t Address(uint32_t lsn, uint32_t unit = 0) const
	{
		return prefix + static_cast<uint64_t>(lsn) * (unit ? unit : block) + payload;
	}
};

inline bool IsDescriptor(const uint8_t* data)
{
	return std::memcmp(data + 1, "CD001", 5) == 0;
}

// CHD v2 track metadata marks a stored INDEX 00 with PGTYPE:V...
// Other pregaps are virtual and consume no bytes in the image.
inline uint32_t StoredPregap(std::string_view track)
{
	const auto pos = track.find(" PREGAP:");
	if (pos == std::string_view::npos || track.find(" PGTYPE:V") == std::string_view::npos)
		return 0;
	track.remove_prefix(pos + 8);
	uint32_t frames = 0;
	const auto parsed = std::from_chars(track.data(), track.data() + track.size(), frames);
	return parsed.ec == std::errc{} && frames <= UINT32_MAX / 2448 ? frames : 0;
}

// Only follow a contiguous descriptor set. A boot record can precede the PVD;
// an invalid signature or a terminator ends this probe immediately.
template <typename ReadHeader>
bool Detect(Layout& result, uint32_t unit, ReadHeader read, std::string_view track = {})
{
	// Crop CD CHDs to their main channel. Only flat RAWQ has a known P-W layout.
	static constexpr Layout candidates[] = {
		{2048, 0}, {2352, 24}, {2352, 16}, {2336, 8}, {2448, 24}, {2448, 16}};
	const uint32_t pregap = StoredPregap(track);
	for (unsigned pass = 0; pass < 3; ++pass)
	{
		for (Layout layout : candidates)
		{
			if (unit && (layout.block > unit || layout.block == 2448))
				continue;
			const uint32_t stride = unit ? unit : layout.block;
			if (pass == 1)
			{
				if (unit ? !pregap : stride == 2048)
					continue;
				layout.prefix = unit ? pregap * stride : 150 * 2048; // Nero prefix even for raw tracks
			}
			else if (pass == 2)
			{
				if (pregap == 150)
					continue;
				layout.prefix = 150 * stride;
			}

			for (; layout.primary < 16 + 256; ++layout.primary)
			{
				const uint8_t* header = read(layout);
				if (!header || !IsDescriptor(header) || header[0] == 255)
					break;
				if (header[0] == 1)
				{
					layout.cooked_mode1 = layout.block == 2048 && track.find(" TYPE:MODE1 ") != std::string_view::npos;
					result = layout;
					return true;
				}
			}
		}
	}
	return false;
}
} // namespace DiscLayout
