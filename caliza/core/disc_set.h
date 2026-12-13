// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "contract.h"

#include <algorithm>
#include <utility>

namespace caliza
{
struct DiscSet
{
	std::vector<std::string> images;
	std::string current;

	// The startup disc stays selectable on resume, but must not replace
	// the disc whose sector positions were captured in the state.
	static DiscSet Prepare(std::vector<std::string> images, const std::string& game,
		const std::string& startup, bool resuming, const std::string& resume_disc)
	{
		DiscSet set{std::move(images), game};
		if (set.images.empty())
			set.images.push_back(game);
		if (!startup.empty() && startup != game)
		{
			set.images.erase(std::remove(set.images.begin(), set.images.end(), startup), set.images.end());
			set.images.insert(set.images.begin(), startup);
			if (!resuming)
				set.current = startup;
		}
		if (resuming && !resume_disc.empty() &&
			std::find(set.images.begin(), set.images.end(), resume_disc) != set.images.end())
			set.current = resume_disc;
		return set;
	}

	// One-based like the pause menu. Zero means the drive is empty or the
	// companion inserted an image outside the original set.
	int IndexOf(const std::string& image) const
	{
		const auto it = std::find(images.begin(), images.end(), image);
		return it == images.end() ? 0 : static_cast<int>(it - images.begin()) + 1;
	}

	std::string Next() const
	{
		return images.empty() ? std::string() : images[IndexOf(current) % images.size()];
	}
};
} // namespace caliza
