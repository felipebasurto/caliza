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
	for (const char* serial : {"SLES-51897", "SLES-52725"})
	{
		assert(PresetSection(presets, serial, section));
		const auto values = ReadState(FilterPresetForPlatform(section)).kv;
		const std::map kv(values.begin(), values.end());
		assert(kv.at("EmuCore/Speedhacks/EECycleRate") == "-1");
		assert(kv.at("EmuCore/Speedhacks/EECycleSkip") == "1");
		assert(kv.at("EmuCore/Speedhacks/vuThread") == "true");
		assert(kv.at("upscale_multiplier") == "1");
		assert(kv.at("pgsSuperSampling") == "0");
		assert(!kv.count("Caliza/Renderer"));
	}
	assert(PresetSection(presets, "@global", section));
	const auto defaults = ReadState(FilterPresetForPlatform(section)).kv;
	const std::map global(defaults.begin(), defaults.end());
	assert(!global.count("EmuCore/Speedhacks/EECycleRate"));
	assert(!global.count("upscale_multiplier"));
	assert(FilterPresetForPlatform("upscale_multiplier = 6\nEmuCore/Speedhacks/EECycleRate = 1\n").empty());
}
