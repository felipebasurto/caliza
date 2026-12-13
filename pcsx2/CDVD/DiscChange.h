// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+
#pragma once

#include "CDVDcommon.h"
#include "common/Error.h"

// Tray timing and UI notifications belong to VMManager. Keep the actual
// source change, cache invalidation and recovery in one drive operation.
namespace CDVDChange
{
enum class Result { Mounted, Restored, Empty };

inline Result Mount(CDVD_SourceType source, const std::string& path, Error& error, Error& restore_error,
	bool (*open)(Error*) = DoCDVDopen)
{
	const auto old_source = CDVDsys_GetSourceType();
	const std::string previous_path = CDVDsys_GetFile(source);
	CDVDsys_ChangeSource(source);
	if (source == CDVD_SourceType::NoDisc)
		CDVDsys_SetFile(source, {});
	else if (!path.empty())
		CDVDsys_SetFile(source, path);
	if (open(&error))
		return Result::Mounted;

	// Restore the failed source's path as well. A later request to reopen
	// the drive by type must never retry the rejected filename implicitly.
	CDVDsys_SetFile(source, previous_path);
	CDVDsys_ChangeSource(old_source);
	if (open(&restore_error))
		return Result::Restored;

	CDVDsys_ChangeSource(CDVD_SourceType::NoDisc);
	CDVDsys_SetFile(CDVD_SourceType::NoDisc, {});
	open(nullptr);
	return Result::Empty;
}
} // namespace CDVDChange
