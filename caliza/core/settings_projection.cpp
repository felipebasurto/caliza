#include "settings_projection.h"

#include <cstdlib>
#include <cmath>

namespace caliza::settings
{
namespace
{
SettingKind KindFor(const SettingDef& def)
{
	if (def.type == ValueType::Boolean)
		return SettingKind::Toggle;
	if (def.type == ValueType::Number)
		return SettingKind::Number;
	if (!def.choices.empty() || def.type == ValueType::Choice || def.type == ValueType::MemoryCardFile || def.type == ValueType::GroupList)
		return SettingKind::Choice;
	return SettingKind::Text;
}

bool RestartRequired(ApplyTiming timing)
{
	return timing == ApplyTiming::NextLaunch || timing == ApplyTiming::NextApplicationStart || timing == ApplyTiming::NextMenuOpen;
}

bool IncludeRow(const SettingDef& def, const ProjectionOptions& options)
{
	if (def.presentation == Presentation::Hidden || !HasScope(def.scopes, options.scope))
		return false;
	if (!HasRenderer(def.renderer_mask, RendererMaskFor(options.renderer)))
		return false;
	if (!options.include_composite_memory_cards && def.presentation == Presentation::Composite)
		return false;
	return true;
}

std::string ValueFor(const ProjectionOptions& options, const std::string& key, const std::string& fallback)
{
	const auto value = options.values.find(key);
	if (value != options.values.end())
		return value->second;
	const auto base = options.base_values.find(key);
	if (base != options.base_values.end())
		return base->second;
	return fallback;
}

double NumberOr(const std::string& text, double fallback)
{
	char* end = nullptr;
	const double value = std::strtod(text.c_str(), &end);
	return end == text.c_str() ? fallback : value;
}

bool Nearly(double a, double b)
{
	return std::fabs(a - b) < 0.01;
}

void ProjectResolution(const ProjectionOptions& options, SettingItem* item)
{
	const SettingDef* pgs_def = FindSettingByKey("pgsSuperSampling");
	const std::string pgs_default = pgs_def ? pgs_def->default_value : "0";
	const ResolutionPresentationState state = ResolutionPresentation(options.renderer,
		ValueFor(options, "upscale_multiplier", "1"), ValueFor(options, "pgsSuperSampling", pgs_default));
	item->choices.clear();
	for (const Choice& choice : state.choices)
		item->choices.push_back({choice.value, choice.label});
	item->value = state.value;
	item->description = state.description;
}

bool ResolutionModified(const ProjectionOptions& options)
{
	const double upscale = NumberOr(ValueFor(options, "upscale_multiplier", "1"), 1.0);
	const double ss = NumberOr(ValueFor(options, "pgsSuperSampling", "0"), 0.0);
	if (options.renderer == RendererKind::ParallelGS)
		return !Nearly(upscale, 1.0) || !Nearly(ss, 0.0);
	return !Nearly(upscale, 1.0);
}
} // namespace

std::vector<SettingCategory> ProjectSettings(const ProjectionOptions& options)
{
	std::vector<SettingCategory> out;
	const bool automatic_fixes = !options.game_fixes.empty() && !Truthy(ValueFor(options, "UserHacks", "false"));
	for (const GroupDef& group : Groups())
	{
		if (!HasScope(group.scopes, options.scope))
			continue;
		SettingCategory category;
		category.id = group.id;
		category.label = group.title;
		for (const SettingDef* def_ptr : SettingsInGroup(group.id))
		{
			const SettingDef& def = *def_ptr;
			if (!IncludeRow(def, options))
				continue;
			SettingItem item;
			item.id = def.id;
			item.label = def.label;
			item.description = def.hint;
			item.kind = KindFor(def);
			item.restart_required = RestartRequired(def.apply_timing);
			item.value = ValueFor(options, def.compatibility_key, def.default_value);
			item.modified = (options.values.count(def.compatibility_key) || options.base_values.count(def.compatibility_key)) &&
				!SameSettingValue(def, item.value, def.default_value);
			if (automatic_fixes && def.manual_hardware_fix && !options.values.count(def.compatibility_key))
			{
				const auto fix = options.game_fixes.find(def.compatibility_key);
				if (fix != options.game_fixes.end())
				{
					item.value = fix->second;
					item.modified = false;
				}
			}
			item.game_scoped = HasScope(def.scopes, ScopeMask::Game);
			for (const Choice& choice : def.choices)
				item.choices.push_back({choice.value, choice.label});
			if (def.id == "display.upscale-multiplier")
			{
				ProjectResolution(options, &item);
				item.modified = ResolutionModified(options);
			}
			else if (def.id == "performance.eecycle-rate")
			{
				const ValidationResult validation = ValidateValue(def, item.value);
				if (!validation.ok)
				{
					item.description = "Custom EE cycle rate read from an earlier setting (" + item.value + "); it is preserved until you choose a safe value or reset the row. " + item.description;
					item.value = "custom";
				}
			}
			category.items.push_back(std::move(item));
		}
		if (!category.items.empty())
			out.push_back(std::move(category));
	}
	return out;
}

size_t VisibleProjectedSettingCount(ScopeMask scope, RendererKind renderer)
{
	ProjectionOptions options;
	options.scope = scope;
	options.renderer = renderer;
	size_t count = 0;
	for (const SettingCategory& category : ProjectSettings(options))
		count += category.items.size();
	return count;
}
} // namespace caliza::settings
