// Host replay of the Estratos shell's library frame and cover discovery paths.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "caliza/core/backend.h"
#include "caliza/core/ui_model.h"
#ifdef CALIZA_BASELINE
#include "ps5/frontend/fe_covers.h"
#else
#include "caliza/native/cover_batch.h"
#endif

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>

using namespace caliza;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

struct Timer
{
	Clock::time_point start = Clock::now();
	std::clock_t cpu = std::clock();

	void Report(const char* label) const
	{
		const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
		std::printf("%s wall_ms=%.3f cpu_ms=%.3f\n", label, ms, 1000.0 * (std::clock() - cpu) / CLOCKS_PER_SEC);
	}
};

// Sample the database's quoted names as text, not as a general-purpose YAML parser.
static std::vector<std::string> Titles()
{
	std::ifstream file("bin/resources/GameIndex.yaml");
	std::vector<std::string> titles;
	std::string line;
	while (std::getline(file, line))
		if (line.compare(0, 9, "  name: \"") == 0 && line.back() == '"')
			titles.push_back(line.substr(9, line.size() - 10));
	assert(titles.size() > 10000);
	return titles;
}

static void Frame(UiModel& model, const Snapshot& snapshot, Input input, bool publish)
{
	// Before incremental refresh the shell had to pass the full snapshot on every frame.
#ifndef CALIZA_BASELINE
	if (!publish)
		return model.TickCurrent({}, input, 1.0 / 60);
#else
	(void)publish;
#endif
	model.Tick(snapshot, {}, input, 1.0 / 60);
}

static void Frames(int count)
{
	const auto titles = Titles();
	Snapshot s;
	s.bios.present = true;
	for (int i = 0; i < count; ++i)
	{
		GameEntry& g = s.games.emplace_back();
		g.title = titles[(i * 7919) % titles.size()];
		g.region = i % 2 ? "Europe" : "USA";
		g.serial = "SLUS-" + std::to_string(10000 + i);
		g.file = g.title + " (" + g.region + ") [" + g.serial + "].chd";
		g.id = g.path = "/mnt/usb0/games/" + g.file;
		g.bytes = 3000000000ULL + i;
		g.playtime_minutes = i;
		g.favorite = i % 4 == 0;
		g.badges = {"Patched", "HD"};
	}
	UiModel model;
	model.Tick(s, {}, {}, 2.0);
	Input enter;
	enter.cross = true;
	model.Tick(s, {}, enter, 1.0 / 60);
	assert(model.screen() == Screen::Library);
	for (bool moving : {false, true})
	{
		size_t tiles = 0;
		std::string last_focus;
		Timer timer;
		for (int i = 0; i < 60; ++i)
		{
			Input pad;
			pad.down = moving && (i % 2 == 0);
			if (i % 15 == 0)
				++s.revision;
			Frame(model, s, pad, i % 15 == 0);
			const UiView view = model.BuildView();
			tiles += view.tiles.size();
			assert(!view.focus_id.empty());
			if (i && pad.down)
				assert(view.focus_id != last_focus);
			last_focus = view.focus_id;
		}
		timer.Report(moving ? "scroll60" : "idle60");
		std::printf("tiles=%zu focus=%s\n", tiles, last_focus.c_str());
	}
}

static void DiscChoices(int count)
{
	const auto titles = Titles();
	Snapshot s;
	s.bios.present = true;
	s.settings.push_back({"discs", "Discs", {}});
	for (const auto* id : {"discs.elf-disc-image", "discs.cheat-disc-image"})
	{
		auto& item = s.settings.front().items.emplace_back();
		item.kind = SettingKind::Choice;
		item.id = id;
		for (int i = 0; i < count; ++i)
		{
			const auto& title = titles[(i * 7919) % titles.size()];
			item.choices.push_back({title + " [" + std::to_string(i) + "]", title});
		}
		item.value = item.choices[count / 2].value;
	}
	UiModel model;
	model.Tick(s, {}, {}, 2);
	for (auto key : {&Input::down, &Input::down, &Input::cross, &Input::right})
	{
		Input input;
		input.*key = true;
		Frame(model, s, input, false);
		Frame(model, s, {}, false);
	}
	assert(model.screen() == Screen::Settings);
	Timer timer;
	for (int i = 0; i < 60; ++i)
	{
		Frame(model, s, {}, i % 15 == 0);
		auto view = model.BuildView();
		assert(view.items.size() == 2 && view.items.front().option_index == count / 2);
		assert(view.items.front().value == s.settings.front().items.front().choices[count / 2].label);
	}
	timer.Report("disc_choices60");
}

// Supply known serials instead of requiring disc images or a BIOS.
struct Inspector final : ImageInspector
{
	std::string cache;
#ifndef CALIZA_BASELINE
	std::unique_ptr<CoverBatch> covers;
	void EndScan() override { covers.reset(); }
#endif

	bool Inspect(GameEntry& game) override
	{
		fe::GameInfo info;
		info.path = game.path;
		info.stem = fs::path(game.file).stem().string();
		game.serial = info.serial = info.stem.substr(0, 10);
		game.title = info.title = info.stem;
#ifdef CALIZA_BASELINE
		game.cover_path = fe::CoverFinder("", cache).Best(info).path;
#else
		if (!covers)
			covers = std::make_unique<CoverBatch>("", "", cache);
		game.cover_path = covers->Resolve(info);
#endif
		return true;
	}
};

static void Scan(int count)
{
	char tmp[] = "/tmp/caliza-bench-XXXXXX";
	if (!mkdtemp(tmp))
		std::abort();
	const fs::path root(tmp);
	fs::create_directory(root / "games");
	fs::create_directory(root / "cache");
	for (int i = 0; i < count; ++i)
	{
		const auto serial = "SLUS-" + std::to_string(10000 + i);
		const auto stem = serial + " - Library adventure (USA)";
		std::ofstream(root / "games" / (stem + ".chd")) << 'x';
		if (i % 4 == 0)
			std::ofstream(root / "games" / (stem + ".JpG")) << 'x';
		else
			std::ofstream(root / "cache" / (serial + ".missing")) << "404\n";
	}
	{
		BackendOptions opts;
		opts.discovery.usb_roots.clear();
		opts.discovery.extended_roots.clear();
		opts.data_root = opts.discovery.internal_root = tmp;
		auto inspector = std::make_shared<Inspector>();
		inspector->cache = (root / "cache").string();
		opts.image_inspector = inspector;
		StorageBackend backend(opts);
		for (int run = 0; run < 2; ++run)
		{
			Command cmd;
			cmd.type = CommandType::ScanSource;
			cmd.id = "internal:games";
			Timer timer;
			const auto id = backend.Post(cmd);
			bool done = false;
			while (!done)
			{
				for (const auto& event : backend.PollEvents())
				{
					assert(event.status != CommandStatus::Failed);
					done |= event.command == id && event.status == CommandStatus::Succeeded;
				}
				assert(Clock::now() - timer.start < std::chrono::seconds(60));
				if (!done)
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			timer.Report(run ? "rescan" : "scan");
			const auto snapshot = backend.GetSnapshot();
			assert(snapshot.games.size() == static_cast<size_t>(count));
			const auto found = std::count_if(snapshot.games.begin(), snapshot.games.end(),
				[](const GameEntry& g) { return !g.cover_path.empty(); });
			assert(found == (count + 3) / 4);
#ifndef CALIZA_BASELINE
			CoverBatch downloads("", "", inspector->cache);
#endif
			int queued = 0;
			for (const auto& game : snapshot.games)
			{
				if (!game.cover_path.empty())
					continue;
				fe::GameInfo info;
				info.serial = game.serial;
				info.path = game.path;
				info.stem = info.title = game.title;
#ifdef CALIZA_BASELINE
				queued += fe::CoverFinder("", inspector->cache).Best(info).path.empty();
#else
				queued += downloads.Queue(info, CoverBatch::Request::Automatic);
#endif
			}
#ifndef CALIZA_BASELINE
			assert(queued == 0);
#endif
			std::printf("beside=%td automatic_candidates=%d\n", found, queued);
		}
	}
	fs::remove_all(root);
}

int main(int argc, char** argv)
{
	const int count = argc == 3 ? std::atoi(argv[2]) : 1000;
	assert(count >= 160 && count <= 50000);
	if (argc > 1 && std::string(argv[1]) == "scan")
		Scan(count);
	else if (argc > 1 && std::string(argv[1]) == "choices")
		DiscChoices(count);
	else
		Frames(count);
	rusage usage{};
	getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
	usage.ru_maxrss /= 1024;
#endif
	std::printf("games=%d process_peak_KiB=%ld\n", count, usage.ru_maxrss);
}
