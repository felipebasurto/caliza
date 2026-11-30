// SPDX-FileCopyrightText: 2026 Caliza contributors
// SPDX-License-Identifier: GPL-3.0+

#include "pcsx2/GS/Renderers/Vulkan/VKPipelineCacheStore.h"

#include <cstdio>

namespace Store = VKPipelineCacheStore;

static int s_failures = 0;

#define CHECK(x) \
	do \
	{ \
		if (!(x)) \
		{ \
			std::printf("FAIL line %d: %s\n", __LINE__, #x); \
			s_failures++; \
		} \
	} while (0)

int main()
{
	// The boot burst is saved once it goes quiet, without waiting for the interval.
	Store::Clock clock;
	CHECK(!clock.ShouldSave(100.0, true));
	clock.OnPipeline(1.0);
	CHECK(!clock.ShouldSave(1.0 + Store::QUIET_SECONDS - 0.1, false));
	CHECK(clock.ShouldSave(1.0 + Store::QUIET_SECONDS, false));

	// The next save waits for the interval, unless the game is paused.
	clock.OnSaved(10.0);
	CHECK(!clock.ShouldSave(1000.0, false));
	clock.OnPipeline(12.0);
	CHECK(!clock.ShouldSave(12.0 + Store::QUIET_SECONDS, false));
	CHECK(clock.ShouldSave(12.1, true));
	CHECK(clock.ShouldSave(10.0 + Store::INTERVAL_SECONDS, false));

	// A cache that never gets quiet is still saved.
	clock.OnSaved(50.0);
	for (double t = 60.0; t <= 60.0 + Store::MAX_UNSAVED_SECONDS; t += 1.0)
		clock.OnPipeline(t);
	CHECK(clock.ShouldSave(60.0 + Store::MAX_UNSAVED_SECONDS, false));

	// Only the driver that wrote the file reads it back.
	const std::uint8_t data[] = {1, 2, 3, 4, 5};
	std::vector<std::uint8_t> file = Store::Wrap("driver-a", data, sizeof(data));
	std::vector<std::uint8_t> other = file;
	CHECK(!Store::Unwrap("driver-b", &other));
	CHECK(other == file);
	CHECK(!Store::Unwrap("", &other));
	CHECK(Store::Unwrap("driver-a", &file));
	CHECK(file == std::vector<std::uint8_t>(data, data + sizeof(data)));

	// A bare driver blob (written before the header existed) and a cut file are refused.
	std::vector<std::uint8_t> bare(256, 7);
	CHECK(!Store::Unwrap("driver-a", &bare));
	std::vector<std::uint8_t> cut = Store::Wrap("driver-a", data, sizeof(data));
	cut.resize(Store::HEADER_SIZE);
	CHECK(!Store::Unwrap("driver-a", &cut));

	std::printf("vk pipeline cache store: %s\n", s_failures ? "FAIL" : "PASS");
	return s_failures ? 1 : 0;
}
