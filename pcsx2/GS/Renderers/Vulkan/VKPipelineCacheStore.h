// SPDX-FileCopyrightText: 2026 Caliza contributors
// SPDX-License-Identifier: GPL-3.0+

#pragma once

// When to save the Vulkan pipeline cache during play, and how the saved file names the driver that made it.
// No Vulkan or PCSX2 dependencies, so the host tests can build it (ps4/tests/test_vk_pipeline_cache_store.cpp).
//
// The PS4 title ends through sceSystemServiceLoadExec without destroying the GS device, so a cache written only
// by the destructor is lost. RADV is built with its disk cache off, which makes this file the only compiled
// pipeline that survives a restart. RADV's cache UUID comes from the Mesa commit alone and does not change with
// the PS4 patches on top of it, so the file also carries a hash of the driver libraries.
// Needs proper testing on the console: RADV loading a saved cache there, and the time a save takes.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace VKPipelineCacheStore
{
	// Seconds without a new pipeline before saving: a burst (a scene change) is saved once.
	inline constexpr double QUIET_SECONDS = 5.0;
	// Seconds between two saves, so a game that keeps adding pipelines doesn't serialize the cache all the time.
	inline constexpr double INTERVAL_SECONDS = 30.0;
	// A cache that never gets quiet is saved anyway after this long.
	inline constexpr double MAX_UNSAVED_SECONDS = 120.0;

	struct Clock
	{
		bool unsaved = false;
		bool saved_before = false;
		double first_unsaved = 0.0;
		double last_pipeline = 0.0;
		double last_save = 0.0;

		void OnPipeline(double now)
		{
			if (!unsaved)
				first_unsaved = now;
			unsaved = true;
			last_pipeline = now;
		}

		void OnSaved(double now)
		{
			unsaved = false;
			saved_before = true;
			last_save = now;
		}

		// paused: nobody sees a stall, and the next thing may be closing the title.
		bool ShouldSave(double now, bool paused) const
		{
			if (!unsaved)
				return false;
			if (paused || now - first_unsaved >= MAX_UNSAVED_SECONDS)
				return true;
			return now - last_pipeline >= QUIET_SECONDS && (!saved_before || now - last_save >= INTERVAL_SECONDS);
		}
	};

	inline constexpr char MAGIC[8] = {'C', 'Z', 'V', 'K', 'P', 'C', '0', '1'};
	inline constexpr std::size_t ID_SIZE = 32;
	inline constexpr std::size_t HEADER_SIZE = sizeof(MAGIC) + ID_SIZE;

	// MAGIC, the driver id (zero padded, cut at ID_SIZE), then the driver's own cache data.
	inline std::vector<std::uint8_t> Wrap(std::string_view driver_id, const std::uint8_t* data, std::size_t size)
	{
		std::vector<std::uint8_t> out(HEADER_SIZE + size, 0);
		std::memcpy(out.data(), MAGIC, sizeof(MAGIC));
		std::memcpy(out.data() + sizeof(MAGIC), driver_id.data(), driver_id.size() < ID_SIZE ? driver_id.size() : ID_SIZE);
		if (size != 0)
			std::memcpy(out.data() + HEADER_SIZE, data, size);
		return out;
	}

	// Replaces the file's bytes with the driver's data. False (bytes untouched) for another driver's file, a file
	// without the header, or an empty id.
	inline bool Unwrap(std::string_view driver_id, std::vector<std::uint8_t>* file)
	{
		if (driver_id.empty() || file->size() <= HEADER_SIZE)
			return false;
		const std::vector<std::uint8_t> expected = Wrap(driver_id, nullptr, 0);
		if (std::memcmp(file->data(), expected.data(), HEADER_SIZE) != 0)
			return false;
		file->erase(file->begin(), file->begin() + HEADER_SIZE);
		return true;
	}
} // namespace VKPipelineCacheStore
