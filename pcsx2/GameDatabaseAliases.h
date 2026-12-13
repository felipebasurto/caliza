// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+
#pragma once

namespace GameDatabaseAliases
{
struct Entry
{
	const char* serial;
	const char* from;
	const char* name;
};

// A real entry for the alias always wins. Never inherit another disc's patches,
// dynamic patterns or memory-card filters.
inline constexpr Entry Orbis[] = {
	// vk-285-127: BT4 Beta 14 REV2 ENG (CRC 428113C2) needs BT3's shadow fixes.
	{"SLUS-21978", "SLUS-21678", "Dragon Ball Z - Budokai Tenkaichi 4 (fan mod of Budokai Tenkaichi 3)"},
};
} // namespace GameDatabaseAliases
