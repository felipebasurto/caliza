// SPDX-License-Identifier: LGPL-3.0+
#pragma once

#include <cstddef>

// GS thread only. Querying the size is cheap; materializing the blob also
// hashes its entire contents on the GS thread, before the disk worker takes it.
class PGSCacheCheckpoint
{
public:
	bool ShouldSnapshot(size_t size, size_t saved, bool periodic)
	{
		if (!size || size > 64 * 1024 * 1024 || size == saved)
		{
			m_deferred_base = 0;
			return false;
		}

		// Coalesce small growth on a warm cache for at most one more
		// checkpoint. Cold starts, large bursts, replacement and VM stop
		// are immediate. Retry a failed write until 'saved' acknowledges it.
		if (periodic && saved >= 8 * 1024 * 1024 && size > saved && size - saved < saved / 128 &&
			m_deferred_base != saved)
		{
			m_deferred_base = saved;
			return false;
		}
		return true;
	}

private:
	size_t m_deferred_base = 0;
};
