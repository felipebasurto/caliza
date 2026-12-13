// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string_view>

namespace CalizaTune
{
// A readback may be a texture upload for the next frame. High wait time is
// not proof that it is safe to return stale GS memory.
inline bool NeedsAccurateReadbacks(std::string_view serial)
{
	return serial == "SLUS-21148" || serial == "SLES-52993" || serial == "SLED-53066";
}

struct ReadbackStreak
{
	unsigned slow = 0;
	unsigned many = 0;

	int Sample(bool enabled, float speed, unsigned fps, uint64_t waits, double ms)
	{
		if (!enabled || !(speed > 5.0f && speed < 92.0f) || !fps)
		{
			slow = many = 0;
			return 0;
		}
		slow = waits >= 3 && ms >= 150.0 && ms >= 10.0 * waits ? slow + 1 : 0;
		many = waits >= 20 && ms >= 300.0 && waits * 2 >= 3ull * fps ? many + 1 : 0;
		return slow >= 3 ? 1 : many >= 5 ? 2 : 0;
	}
};

// Fixed-duration windows use advancing guest VSyncs, never a stale FPS
// sample, generated frames, or time spent in the firmware.
struct Window
{
	static constexpr unsigned Samples = 20;
	double elapsed = 0;
	double emulated = 0;
	unsigned samples = 0;
	int dips = 0;
	float avg = 0;

	bool Add(uint64_t frames, double seconds, float hz)
	{
		if (!frames || !(seconds > 0 && seconds <= 0.75) || !(hz >= 20 && hz <= 120))
			return false;
		const double guest = frames / static_cast<double>(hz);
		elapsed += seconds;
		emulated += guest;
		++samples;
		// A quarter second of PAL is 12.5 frames. Do not turn counter
		// quantization into a dip; the overall average uses every frame.
		if (frames + 0.5 < 0.94 * seconds * hz)
			++dips;
		avg = static_cast<float>(100.0 * emulated / elapsed);
		return true;
	}

	bool Passes() const
	{
		return samples == Samples && elapsed >= 4.9 && avg >= 98.0f && avg <= 105.0f && dips <= 3;
	}
};
} // namespace CalizaTune
