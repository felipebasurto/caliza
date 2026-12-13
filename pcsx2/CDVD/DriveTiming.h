// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+
#pragma once

#include <cmath>
#include <cstdint>
#include <limits>

namespace CDVDTiming
{
// PCSX2 68cca1216b and 1e4f91a1c2. Constant angular velocity is
// constrained by the outer edge of the disc, not the inner CLV speed.
constexpr uint32_t MinRPM(bool cd)
{
	return cd ? 214 : 570;
}

inline uint32_t RotationCycles(bool cd, uint32_t speed, uint32_t clock)
{
	const float rotations_per_second = static_cast<float>(MinRPM(cd) * speed) / 60.0f;
	return speed ? static_cast<uint32_t>((clock / 1000.0f) * (1000.0f / rotations_per_second)) : 0;
}

inline int TransitionCycles(bool cd, uint32_t previous, uint32_t current, uint32_t clock)
{
	if (!previous || !current || previous == current)
		return 0;
	const float old_rpm = (static_cast<float>(clock) / previous) * 60.0f;
	const float new_rpm = (static_cast<float>(clock) / current) * 60.0f;
	const float max_rpm = static_cast<float>(MinRPM(cd) * (cd ? 24 : 4));
	const float cycles = ((clock / 3.0f) / max_rpm) * std::abs(new_rpm - old_rpm);
	// A stale rotation period restored from a state must not overflow an IOP deadline.
	return cycles < static_cast<float>(std::numeric_limits<int>::max()) ? static_cast<int>(cycles) : 0;
}

constexpr bool InReadAhead(uint32_t from, uint32_t to, uint32_t buffered)
{
	return to >= from && to - from < buffered;
}
} // namespace CDVDTiming
