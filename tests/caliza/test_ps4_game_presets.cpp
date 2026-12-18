// SPDX-License-Identifier: GPL-3.0-or-later
#include "ps5/frontend/fe_settings.h"
#include <cassert>
#include <fstream>
#include <iterator>
#include <map>

int main()
{
	using namespace fe::settings;
	std::ifstream input("ps5/frontend/assets/presets.ini");
	const std::string presets((std::istreambuf_iterator<char>(input)), {});
	std::string section;
	struct Game
	{
		const char* serial;
		const char* renderer;
		bool tuned;
	};
	const Game games[] = {
		{"SLES-51897", "paraLLEl", true},
		{"SLES-52725", "Hardware", true},
		{"SLES-50120", "Hardware", false},
		{"SCES-53133", "paraLLEl", false},
		{"SCES-54206", "paraLLEl", true},
		{"SLES-52584", "paraLLEl", true},
		{"SLES-54945", "paraLLEl", false},
		{"SLES-53797", "paraLLEl", false},
		{"SLES-53443", "paraLLEl", false},
	};
	for (const auto& [serial, renderer, tuned] : games)
	{
		assert(PresetSection(presets, serial, section));
		const auto values = ReadState(FilterPresetForPlatform(section)).kv;
		const std::map kv(values.begin(), values.end());
		assert(kv.at("EmuCore/Speedhacks/EECycleRate") == (tuned ? "-1" : "0"));
		assert(kv.at("EmuCore/Speedhacks/EECycleSkip") == (tuned ? "1" : "0"));
		assert(kv.at("EmuCore/Speedhacks/vuThread") == "true");
		assert(kv.at("upscale_multiplier") == "1");
		assert(kv.at("pgsSuperSampling") == "0");
		assert(kv.at("Caliza/Renderer") == renderer);
		assert(kv.size() == 6);
	}
	assert(PresetSection(presets, "@global", section));
	const auto defaults = ReadState(FilterPresetForPlatform(section)).kv;
	const std::map global(defaults.begin(), defaults.end());
	assert(!global.count("EmuCore/Speedhacks/EECycleRate"));
	assert(!global.count("upscale_multiplier"));
	assert(FilterPresetForPlatform("upscale_multiplier = 6\nEmuCore/Speedhacks/EECycleRate = 1\n").empty());
}
