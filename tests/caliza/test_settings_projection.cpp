#include "caliza/core/settings_projection.h"

#include <iostream>
#include <set>
#include <string>

using caliza::SettingCategory;
using caliza::SettingItem;
using caliza::settings::ProjectionOptions;
using caliza::settings::ProjectSettings;
using caliza::settings::RendererKind;
using caliza::settings::ScopeMask;
using caliza::settings::VisibleProjectedSettingCount;

static bool Fail(const std::string& message)
{
	std::cerr << "FAIL: " << message << "\n";
	return false;
}

static const SettingItem* FindItem(const std::vector<SettingCategory>& categories, const std::string& id)
{
	for (const SettingCategory& category : categories)
		for (const SettingItem& item : category.items)
			if (item.id == id)
				return &item;
	return nullptr;
}

static bool HasItem(const std::vector<SettingCategory>& categories, const std::string& id)
{
	return FindItem(categories, id) != nullptr;
}

static bool ChoiceValuesAre(const SettingItem* item, std::initializer_list<const char*> values)
{
	if (!item || item->choices.size() != values.size())
		return false;
	size_t index = 0;
	for (const char* value : values)
	{
		if (item->choices[index].value != value)
			return false;
		index++;
	}
	return true;
}

int main()
{
	ProjectionOptions options;
	options.scope = ScopeMask::Global;
	const std::vector<SettingCategory> global = ProjectSettings(options);
	if (global.empty()) return Fail("global projection is empty") ? 0 : 1;
	size_t count = 0;
	std::set<std::string> ids;
	bool found_vu_clamp = false;
	bool found_accessibility = false;
	bool found_memory_composite = false;
	for (const SettingCategory& category : global)
	{
		count += category.items.size();
		for (const SettingItem& item : category.items)
		{
			if (!ids.insert(item.id).second) return Fail("duplicate projected id " + item.id) ? 0 : 1;
			if (item.id == "performance.vu-clamp-mode" && item.kind == caliza::SettingKind::Choice && item.value == "-1" && item.choices.size() == 5 && !item.restart_required && item.game_scoped) found_vu_clamp = true;
			if (item.id == "accessibility.text-scale" && item.value == "100") found_accessibility = true;
			if (item.id == "memory-cards.slot-1-file") found_memory_composite = true;
		}
	}
	const SettingItem* renderer = FindItem(global, "graphics.renderer");
	if (!renderer || renderer->kind != caliza::SettingKind::Choice || renderer->choices.empty()) return Fail("renderer choice projection missing") ? 0 : 1;
	const SettingItem* resolution = FindItem(global, "display.upscale-multiplier");
	if (!ChoiceValuesAre(resolution, {"1", "2", "3"})) return Fail("Vulkan resolution choices are not 1x/2x/3x") ? 0 : 1;
	if (!HasItem(global, "graphics.filter") || !HasItem(global, "graphics.max-anisotropy")) return Fail("Vulkan hardware rows missing") ? 0 : 1;
	if (!found_vu_clamp) return Fail("VU clamp mode projection missing") ? 0 : 1;
	if (!found_accessibility) return Fail("accessibility projection missing") ? 0 : 1;
	if (found_memory_composite) return Fail("memory-card composite leaked into normal settings") ? 0 : 1;
	if (count != VisibleProjectedSettingCount(ScopeMask::Global)) return Fail("count helper mismatch") ? 0 : 1;

	ProjectionOptions pgs;
	pgs.scope = ScopeMask::Global;
	pgs.renderer = RendererKind::ParallelGS;
	pgs.values["Caliza/Renderer"] = "paraLLEl";
	const std::vector<SettingCategory> pgs_rows = ProjectSettings(pgs);
	if (HasItem(pgs_rows, "graphics.filter") || HasItem(pgs_rows, "graphics.max-anisotropy") ||
		HasItem(pgs_rows, "graphics.accurate-blending-unit") || HasItem(pgs_rows, "performance.hwdownload-mode"))
		return Fail("paraLLEl-GS projection exposes hardware-only rows") ? 0 : 1;
	if (!HasItem(pgs_rows, "display.aspect-ratio")) return Fail("paraLLEl-GS projection lost common rows") ? 0 : 1;
	const SettingItem* pgs_resolution = FindItem(pgs_rows, "display.upscale-multiplier");
	if (!ChoiceValuesAre(pgs_resolution, {"1", "2", "3"}) || pgs_resolution->choices[1].label.find("X2") == std::string::npos ||
		pgs_resolution->choices[2].label.find("X4") == std::string::npos)
		return Fail("paraLLEl-GS logical resolution choices missing") ? 0 : 1;

	struct PgsCase { const char* upscale; const char* ss; const char* expected; };
	const PgsCase cases[] = {
		{"1", "0", "1"}, {"1", "1", "2"}, {"2", "0", "3"}, {"2", "2", "3"},
		{"3", "0", "custom"}, {"1", "4", "custom"}, {"1", "5", "custom"},
	};
	for (const PgsCase& test : cases)
	{
		ProjectionOptions state = pgs;
		state.values["upscale_multiplier"] = test.upscale;
		state.values["pgsSuperSampling"] = test.ss;
		const std::vector<SettingCategory> state_rows = ProjectSettings(state);
		const SettingItem* row = FindItem(state_rows, "display.upscale-multiplier");
		if (!row || row->value != test.expected)
			return Fail(std::string("paraLLEl-GS logical mapping failed for ") + test.upscale + "/" + test.ss) ? 0 : 1;
	}

	ProjectionOptions legacy_ee;
	legacy_ee.scope = ScopeMask::Global;
	legacy_ee.values["EmuCore/Speedhacks/EECycleRate"] = "2";
	const std::vector<SettingCategory> ee_rows = ProjectSettings(legacy_ee);
	const SettingItem* ee_row = FindItem(ee_rows, "performance.eecycle-rate");
	if (!ee_row || ee_row->value != "custom" || ee_row->description.find("earlier setting (2)") == std::string::npos)
		return Fail("legacy EE overclock is not shown as a preserved custom value") ? 0 : 1;

	ProjectionOptions software;
	software.scope = ScopeMask::Global;
	software.renderer = RendererKind::Software;
	software.values["Caliza/Renderer"] = "Software";
	const std::vector<SettingCategory> sw_rows = ProjectSettings(software);
	const SettingItem* sw_resolution = FindItem(sw_rows, "display.upscale-multiplier");
	if (!ChoiceValuesAre(sw_resolution, {"1"}) || sw_resolution->value != "1")
		return Fail("software resolution is not fixed to 1x") ? 0 : 1;
	if (HasItem(sw_rows, "graphics.filter") || HasItem(sw_rows, "display.fxaa"))
		return Fail("software projection exposes hardware-only rows") ? 0 : 1;

	ProjectionOptions with_cards;
	with_cards.scope = ScopeMask::Global;
	with_cards.include_composite_memory_cards = true;
	size_t with_card_count = 0;
	bool has_card = false;
	for (const SettingCategory& category : ProjectSettings(with_cards))
	{
		with_card_count += category.items.size();
		for (const SettingItem& item : category.items)
			has_card = has_card || item.id == "memory-cards.slot-1-file";
	}
	if (!has_card || with_card_count <= count) return Fail("optional memory-card composite projection missing") ? 0 : 1;

	std::cout << "settings projection tests passed (" << count << " global rows)\n";
	return 0;
}
