// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../../ps5/frontend/fe_covers.h"

#include <string>
#include <unordered_set>

namespace caliza
{
// Owned by one worker for one scan or download pass. Never reuse a directory
// listing across rescans: a different USB volume may now occupy the same slot.
class CoverBatch
{
public:
	enum class Request { Automatic, RetryMissing, ReplaceOne };

	CoverBatch(const std::string& configured, const std::string& fallback, const std::string& cache)
		: m_primary(configured, cache), m_fallback(fallback, cache),
		  m_use_fallback(!fallback.empty() && fallback != configured), m_cache(cache)
	{
	}

	std::string Resolve(const fe::GameInfo& game)
	{
		auto best = m_primary.Best(game);
		if (best.path.empty() && m_use_fallback)
			best = m_fallback.Best(game);
		return std::move(best.path);
	}

	bool Queue(const fe::GameInfo& game, Request request)
	{
		if (game.serial.empty() || m_queued.count(game.serial))
			return false;
		if (request == Request::Automatic && fe::RecentlyMissing(m_cache, game.serial))
			return false;
		// Two dumps can share a serial but only one might have art beside it.
		if (request != Request::ReplaceOne && !Resolve(game).empty())
			return false;
		m_queued.insert(game.serial);
		return true;
	}

private:
	fe::CoverFinder m_primary, m_fallback;
	bool m_use_fallback;
	std::string m_cache;
	std::unordered_set<std::string> m_queued;
};
} // namespace caliza
