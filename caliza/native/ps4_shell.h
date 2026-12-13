// Caliza native shell adapter: Estratos entry point and orchestrator boundary.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../core/contract.h"
#include <string>

struct OrbisFrontendPaths;

namespace caliza::ps4shell
{
struct ShellResult
{
	ConsoleLaunchRequest launch;
	std::string error;
	bool ui_ran = false;
};

// Runs the Estratos interface on the existing Orbis user/pad/Vulkan/font services and returns the validated
// boot selection. A Game result is a menu handoff only: main-boot still owns PCSX2 creation, BIOS execution,
// save-state policy, disc transport and the re-exec return path. Runtime pause/resume/save/load/disc commands
// are deliberately not faked by this shell while that in-game transport remains unbound.
ShellResult RunEstratos(const OrbisFrontendPaths& paths, const char* build_tag);
} // namespace caliza::ps4shell
