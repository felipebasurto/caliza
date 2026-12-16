// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string_view>

namespace caliza::lab
{
// The candidate builder can specialize this function in its private checkout.
// Only supervised launches use these rules. Interactive and personal play ignore them.
inline bool TryCompatibility(std::string_view serial)
{
	(void)serial;
	return false;
}
} // namespace caliza::lab
