// Focused host tests for Caliza's UI-model boundary: navigation, focus restoration,
// destructive confirmations, folder picking and command posting. Uses a fake Backend;
// no persistence, scanning or VM implementation is tested here.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "../../caliza/core/ui_model.h"

#include <cstdio>
#include <deque>
#include <iostream>
#include <string>
#include <vector>

using namespace caliza;

namespace
{
int g_failures = 0;

#define CHECK(condition) \
	do \
	{ \
		if (!(condition)) \
		{ \
			std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			g_failures++; \
		} \
	} while (0)

struct FakeBackend : Backend
{
	Snapshot snap;
	std::vector<Command> posted;
	std::deque<Command> queue;
	std::vector<CommandEvent> events;
	CommandId next_command = 1;
	std::vector<std::string> browsed;

	Snapshot GetSnapshot() override { return snap; }

	CommandId Post(const Command& command) override
	{
		posted.push_back(command);
		queue.push_back(command);
		return next_command++;
	}

	std::vector<CommandEvent> PollEvents() override
	{
		std::vector<CommandEvent> out = events;
		events.clear();
		return out;
	}

	void Bump()
	{
		snap.revision++;
	}

	void Complete(const Command& command, const std::string& message = "done")
	{
		Bump();
		events.push_back({next_command++, command.type, CommandStatus::Succeeded, snap.revision, message});
	}

	void PumpAll()
	{
		while (!queue.empty())
		{
			Command command = queue.front();
			queue.pop_front();
			switch (command.type)
			{
				case CommandType::AddLibraryFolder:
				{
					LibrarySource source;
					source.id = "source-new";
					source.path = command.path;
					source.label = "Demo USB";
					source.volume_id = "usb0";
					source.state = SourceState::Connected;
					snap.sources.push_back(source);
					Complete(command, "folder added");
					break;
				}
				case CommandType::ScanSource:
					snap.scan.state = ScanState::Complete;
					snap.scan.source_id = command.id;
					Complete(command, "scan complete");
					break;
				case CommandType::SetBiosFolder:
					snap.bios.path = command.path;
					snap.bios.present = true;
					snap.bios.problem.clear();
					Complete(command, "BIOS found");
					break;
				case CommandType::SetAccessibility:
					if (command.id == "text_scale")
						snap.accessibility.text_scale_percent = static_cast<uint32_t>(command.number);
					else if (command.id == "high_contrast")
						snap.accessibility.high_contrast = command.number != 0;
					else if (command.id == "reduce_motion")
						snap.accessibility.reduce_motion = command.number != 0;
					else if (command.id == "large_focus")
						snap.accessibility.large_focus = command.number != 0;
					Complete(command);
					break;
				case CommandType::SelectGame:
					snap.selected_game_id = command.id;
					Complete(command);
					break;
				case CommandType::SetSetting:
					for (SettingCategory& category : snap.settings)
						for (SettingItem& item : category.items)
							if (item.id == command.id)
							{
								item.value = command.value;
								item.modified = true;
							}
					Complete(command);
					break;
				case CommandType::ResetControlBindings:
					for (ControlBinding& binding : snap.controls)
						binding.button = "Default " + binding.action;
					Complete(command, "controls reset");
					break;
				case CommandType::ReturnToLibrary:
					snap.vm.state = VmState::Idle;
					Complete(command, "returned");
					break;
				case CommandType::LaunchGame:
					snap.vm.state = VmState::Running;
					snap.vm.game_id = command.id;
					Complete(command, "launched");
					break;
				default:
					Complete(command);
					break;
			}
		}
	}

	FolderListing BrowseFolder(const std::string& path, const std::string& filter, uint32_t, uint32_t) override
	{
		browsed.push_back(path + "|" + filter);
		FolderListing listing;
		listing.path = path;
		auto add_dir = [&](const std::string& name, uint32_t count) {
			FolderEntry entry;
			entry.name = name;
			entry.path = path + "/" + name;
			entry.directory = true;
			entry.compatible_count = count;
			listing.entries.push_back(entry);
		};
		auto add_image = [&](const std::string& name) {
			FolderEntry entry;
			entry.name = name;
			entry.path = path + "/" + name;
			entry.image = true;
			listing.entries.push_back(entry);
		};
		if (path == "/data/caliza")
		{
			listing.breadcrumbs = {"Internal storage", "caliza"};
			add_dir("Games", 3);
			add_dir("BIOS", 0);
			add_dir("A very long folder name that still has to remain readable", 1);
		}
		else if (path == "/mnt/usb0")
		{
			listing.breadcrumbs = {"USB Storage"};
			add_dir("ps2", 8);
			add_image("Ignore.iso");
			listing.entries.push_back({"HD.ZIP", path + "/HD.ZIP", false, false, true, 0});
		}
		else if (path == "/mnt/usb0/ps2")
		{
			listing.parent = "/mnt/usb0";
			listing.breadcrumbs = {"USB Storage", "ps2"};
			add_image("Game.chd");
			listing.contains_compatible = true;
		}
		else if (path == "/data/caliza/Games")
		{
			listing.parent = "/data/caliza";
			listing.breadcrumbs = {"Internal storage", "caliza", "Games"};
			add_dir("Racing", 2);
			add_image("Alpha One.iso");
			add_image("Beta Field.chd");
			listing.contains_compatible = true;
		}
		else if (path == "/data/caliza/BIOS")
		{
			listing.parent = "/data/caliza";
			listing.breadcrumbs = {"Internal storage", "caliza", "BIOS"};
		}
		else
		{
			listing.parent = "/data/caliza";
			listing.error = "The folder is unavailable";
		}
		if (!filter.empty())
		{
			std::vector<FolderEntry> kept;
			for (const FolderEntry& entry : listing.entries)
				if (entry.name.find(filter) != std::string::npos)
					kept.push_back(entry);
			listing.entries = kept;
		}
		return listing;
	}
};

struct Ctx
{
	FakeBackend backend;
	UiModel model;

	Ctx() : model(&backend) {}
};

void Step(Ctx& ctx, const Input& input = Input(), double dt = 1.0 / 60.0)
{
	ctx.backend.snap = ctx.backend.GetSnapshot();
	ctx.model.Tick(ctx.backend.snap, ctx.backend.PollEvents(), input, dt);
}

void Run(Ctx& ctx, int frames)
{
	for (int i = 0; i < frames; i++)
		Step(ctx);
}

void Tap(Ctx& ctx, bool Input::*button)
{
	Input in;
	in.*button = true;
	Step(ctx);
	Step(ctx, in);
	Step(ctx);
}

void SkipBoot(Ctx& ctx)
{
	Run(ctx, 80);
}

GameEntry MakeGame(const std::string& id, const char* title, const char* source, uint64_t played = 0)
{
	GameEntry game;
	game.id = id;
	game.path = std::string("/games/") + id + ".iso";
	game.file = game.path;
	game.title = title;
	game.region = "USA";
	game.serial = std::string("SCUS-000") + id.back();
	game.source_id = source;
	game.bytes = 1024 * 1024 * 900;
	game.last_played = played;
	return game;
}

Snapshot MakeSnapshot(int game_count = 8, bool bios = true)
{
	Snapshot snap;
	snap.revision = 1;
	snap.build_tag = "host-test";
	snap.data_root = "/data/caliza";
	snap.pause_trigger_chosen = true;
	snap.bios.present = bios;
	snap.bios.path = bios ? "/data/caliza/BIOS" : "";
	if (!bios)
		snap.bios.problem = "No compatible BIOS image was found";

	VolumeInfo internal;
	internal.id = "internal";
	internal.root_path = "/data/caliza";
	internal.label = "Internal storage";
	internal.kind = VolumeKind::Internal;
	internal.present = true;
	internal.readable = true;
	internal.total_bytes = 512ull << 30;
	internal.free_bytes = 220ull << 30;
	snap.volumes.push_back(internal);
	VolumeInfo usb;
	usb.id = "usb0";
	usb.root_path = "/mnt/usb0";
	usb.label = "Demo USB";
	usb.kind = VolumeKind::USB;
	usb.present = true;
	usb.readable = true;
	usb.total_bytes = 128ull << 30;
	usb.free_bytes = 80ull << 30;
	snap.volumes.push_back(usb);

	LibrarySource internal_source;
	internal_source.id = "source-internal";
	internal_source.path = "/data/caliza/Games";
	internal_source.volume_id = "internal";
	internal_source.label = "Internal Games";
	internal_source.state = SourceState::Connected;
	LibrarySource usb_source;
	usb_source.id = "source-usb";
	usb_source.path = "/mnt/usb0/PS2";
	usb_source.volume_id = "usb0";
	usb_source.label = "USB Games";
	usb_source.state = SourceState::Connected;
	snap.sources = {internal_source, usb_source};

	static const char* names[] = {"Alpha One", "Beta Field", "Gamma Coast", "Delta Quarry", "Epsilon Run", "Zeta Hollow", "Eta Relay", "Theta Meridian"};
	for (int i = 0; i < game_count; i++)
	{
		GameEntry game = MakeGame(std::string("g") + char('0' + i), names[i % 8], i % 2 ? "source-usb" : "source-internal", 1000 + i);
		snap.games.push_back(game);
	}

	SettingCategory display{"display", "Display", {}};
	SettingItem resolution;
	resolution.id = "resolution";
	resolution.label = "Resolution";
	resolution.value = "native";
	resolution.kind = SettingKind::Choice;
	resolution.choices = {{"native", "Native"}, {"2x", "2x"}, {"3x", "3x"}};
	display.items.push_back(resolution);
	SettingItem frames;
	frames.id = "frame_limit";
	frames.label = "Frame Limit";
	frames.value = "true";
	frames.kind = SettingKind::Toggle;
	display.items.push_back(frames);
	snap.settings.push_back(display);

	snap.controls = {
		{"confirm", "Confirm", "Cross"},
		{"back", "Back", "Circle"},
		{"pause", "Pause Menu", "Triangle"},
		{"fast-forward", "Fast Forward", "Square"},
	};

	for (int slot = 0; slot < 2; slot++)
	{
		MemoryCardInfo card;
		card.slot = slot;
		card.present = true;
		card.enabled = true;
		card.file = "Mcd00" + std::to_string(slot + 1) + ".ps2";
		card.bytes = 8ull << 20;
		card.used_bytes = (slot + 1) * 128ull * 1024;
		snap.memory_cards.push_back(card);
	}
	snap.diagnostics.build_id = "host-test";
	snap.diagnostics.console_status = "Library Active";
	snap.diagnostics.web_panel_url = "http://ps4.local:8080";
	return snap;
}

void OpenLibrary(Ctx& ctx)
{
	Tap(ctx, &Input::cross); // Home's first entry is Library when Continue is absent.
}

void TypeKeyboardText(Ctx& ctx, const std::string& text)
{
	auto position = [](char c, int& row, int& col) {
		if (c >= 'a' && c <= 'j') { row = 0; col = c - 'a'; return true; }
		if (c >= 'k' && c <= 't') { row = 1; col = c - 'k'; return true; }
		if (c >= 'u' && c <= 'z') { row = 2; col = c - 'u'; return true; }
		if (c >= '0' && c <= '9') { row = 3; col = c - '0'; return true; }
		return false;
	};
	int row = 0, col = 0;
	for (char c : text)
	{
		int tr = 0, tc = 0;
		if (!position(c, tr, tc))
			continue;
		while (row < tr) { Tap(ctx, &Input::down); row++; }
		while (row > tr) { Tap(ctx, &Input::up); row--; }
		while (col < tc) { Tap(ctx, &Input::right); col++; }
		while (col > tc) { Tap(ctx, &Input::left); col--; }
		Tap(ctx, &Input::cross);
	}
}

bool Posted(const Ctx& ctx, CommandType type)
{
	for (const Command& command : ctx.backend.posted)
		if (command.type == type)
			return true;
	return false;
}

void TestBootFirstRunAndPickerRestore()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(0, false);
	SkipBoot(ctx);
	CHECK(ctx.model.screen() == Screen::FirstRun);
	CHECK(ctx.model.FocusIdForTest() == "bios-folder");
	Tap(ctx, &Input::up);
	CHECK(ctx.model.FocusIdForTest() == "bios-folder");
	Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "check-bios");
	Tap(ctx, &Input::up);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::FolderPicker);
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::FirstRun);
	CHECK(ctx.model.FocusIdForTest() == "bios-folder");
}

void TestComputerAccess()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot();
	ctx.backend.snap.diagnostics.computer_status = "012345/7";
	SkipBoot(ctx);
	for (int i = 0; i < 5; ++i)
		Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Diagnostics);
	CHECK(ctx.model.BuildView().items.front().value == "012345");
	Tap(ctx, &Input::triangle);
	CHECK(ctx.model.BuildView().title == "What's new");
	CHECK(ctx.model.BuildView().subtitle == "http://ps4.local:8080#/news");
	Tap(ctx, &Input::cross);
	CHECK(!Posted(ctx, CommandType::ConfirmComputer));
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::Diagnostics);
	CHECK(ctx.model.BuildView().items.front().value == "012345");
	Tap(ctx, &Input::cross);
	Tap(ctx, &Input::cross);
	CHECK(!Posted(ctx, CommandType::ConfirmComputer));
	Tap(ctx, &Input::cross);
	ctx.backend.snap.diagnostics.computer_status = "654321/8";
	Tap(ctx, &Input::right);
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::ConfirmComputer));
	CHECK(!ctx.backend.posted.empty() && ctx.backend.posted.back().id == "012345/7");
}

void TestContinueOnlyWhenValid()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	SkipBoot(ctx);
	CHECK(ctx.model.screen() == Screen::Home);
	UiView view = ctx.model.BuildView();
	CHECK(!view.items.empty() && view.items[0].id == "library");
	ctx.backend.snap.continue_game_id = "g0";
	ctx.backend.snap.continue_valid = true;
	Step(ctx);
	view = ctx.model.BuildView();
	CHECK(!view.items.empty() && view.items[0].id == "continue");
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::LaunchGame));
	CHECK(ctx.backend.posted.back().id == "g0");
}

void TestLargeLibraryWindows()
{
	Ctx ctx;
	auto& snap = ctx.backend.snap;
	snap = MakeSnapshot(0);
	for (int i = 0; i < 2048; ++i)
	{
		const auto id = std::to_string(10000 + i);
		snap.games.push_back(MakeGame(id, id.c_str(), "internal"));
	}
	CHECK(ctx.model.RefreshSnapshot());
	auto tap = [&](bool Input::*button) {
		Input input;
		input.*button = true;
		ctx.model.TickCurrent({}, input, 1.0 / 60);
		ctx.model.TickCurrent({}, {}, 1.0 / 60);
	};
	tap(&Input::cross);
	tap(&Input::cross);
	for (int i = 0; i < 30; ++i)
		tap(&Input::down);
	auto check = [&](size_t index, size_t limit) {
		const UiView view = ctx.model.BuildView();
		CHECK(view.tile_count == snap.games.size());
		CHECK(view.tiles.size() <= limit);
		CHECK(view.first_tile <= index && index < view.first_tile + view.tiles.size());
		CHECK(view.focus_id == "game:" + std::to_string(10000 + index));
		for (size_t i = 0; i < view.tiles.size(); ++i)
		{
			CHECK(view.tiles[i].focused == (view.first_tile + i == index));
			CHECK(view.tiles[i].id == std::to_string(10000 + view.first_tile + i));
		}
	};
	check(150, 30);
	CHECK(ctx.model.BuildView().first_tile % UiModel::kLibraryColumns == 0);
	tap(&Input::r1);
	tap(&Input::right);
	check(151, 9);
	tap(&Input::r1);
	tap(&Input::down);
	check(152, 53);

	// Publish an insertion at the same public revision. Confirm on that frame must
	// still launch the game the user was looking at, not its former neighbour.
	snap.games.push_back(MakeGame("new", "00000", "internal"));
	CHECK(ctx.model.RefreshSnapshot());
	tap(&Input::cross);
	CHECK(!ctx.backend.posted.empty() && ctx.backend.posted.back().id == "10152");
}

void TestImageWarningBeforePlay()
{
	for (bool from_home : {false, true})
	{
		Ctx ctx;
		auto& snap = ctx.backend.snap;
		snap = MakeSnapshot(1);
		snap.games[0].problem = "Disc image may be incomplete.";
		snap.continue_valid = from_home;
		snap.continue_game_id = from_home ? "g0" : "";
		SkipBoot(ctx);
		if (!from_home)
			OpenLibrary(ctx);
		Tap(ctx, &Input::cross);
		CHECK(ctx.model.screen() == Screen::GameDetail);
		CHECK(ctx.model.BuildView().status == snap.games[0].problem);
		CHECK(!Posted(ctx, CommandType::LaunchGame));
		Tap(ctx, &Input::cross);
		CHECK(Posted(ctx, CommandType::LaunchGame));
	}
}

void TestLibraryGridEdgesAndFocusRestore()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(10, true);
	SkipBoot(ctx);
	OpenLibrary(ctx);
	CHECK(ctx.model.screen() == Screen::Library);
	const UiView initial = ctx.model.BuildView();
	CHECK(initial.tiles.size() == 10);
	const std::string t0 = initial.tiles[0].id;
	const std::string t4 = initial.tiles[4].id;
	const std::string t5 = initial.tiles[5].id;
	const std::string t6 = initial.tiles[6].id;
	const std::string t9 = initial.tiles[9].id;
	CHECK(ctx.model.FocusIdForTest() == "game:" + t0);
	Tap(ctx, &Input::left);
	CHECK(ctx.model.FocusIdForTest() == "game:" + t0);
	for (int i = 0; i < 4; i++)
		Tap(ctx, &Input::right);
	CHECK(ctx.model.FocusIdForTest() == "game:" + t4);
	Tap(ctx, &Input::right);
	CHECK(ctx.model.FocusIdForTest() == "game:" + t4);
	Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "game:" + t9);
	Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "game:" + t9);
	Tap(ctx, &Input::up);
	CHECK(ctx.model.FocusIdForTest() == "game:" + t4);
	Tap(ctx, &Input::square);
	CHECK(ctx.model.screen() == Screen::GameDetail);
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::Library);
	CHECK(ctx.model.FocusIdForTest() == "game:" + t4);

	// Switch views with L1/R1 (Grid -> Fan -> List -> Grid) and sort with Options.
	CHECK(ctx.model.BuildView().library_view == LibraryViewMode::Grid);
	Tap(ctx, &Input::r1);
	CHECK(ctx.model.BuildView().library_view == LibraryViewMode::Fan);
	Tap(ctx, &Input::right);
	CHECK(ctx.model.FocusIdForTest() == "game:" + t5);
	Tap(ctx, &Input::r1);
	CHECK(ctx.model.BuildView().library_view == LibraryViewMode::List);
	Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "game:" + t6);
	Tap(ctx, &Input::options);
	CHECK(ctx.model.BuildView().library_sort == LibrarySortMode::Recent);
}

void TestKeyboardSearchAndFocusRestore()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(8, true);
	SkipBoot(ctx);
	OpenLibrary(ctx);
	Tap(ctx, &Input::right);
	Tap(ctx, &Input::triangle);
	CHECK(ctx.model.BuildView().keyboard.open);
	TypeKeyboardText(ctx, "beta");
	Tap(ctx, &Input::triangle);
	UiView view = ctx.model.BuildView();
	CHECK(!view.keyboard.open);
	CHECK(view.tiles.size() == 1);
	CHECK(ctx.model.FocusIdForTest() == "game:g1");
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::Home);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Library);
	CHECK(ctx.model.FocusIdForTest() == "game:g1");
}

void TestDestructiveResetDefaultsToCancel()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	SkipBoot(ctx);
	for (int i = 0; i < 3; i++)
		Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Controls);
	Tap(ctx, &Input::square);
	CHECK(ctx.model.BuildView().dialog.open);
	CHECK(ctx.model.FocusIdForTest() == "dialog:cancel");
	Tap(ctx, &Input::cross);
	CHECK(!Posted(ctx, CommandType::ResetControlBindings));
	Tap(ctx, &Input::square);
	Tap(ctx, &Input::right);
	CHECK(ctx.model.FocusIdForTest() == "dialog:confirm");
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::ResetControlBindings));
}

void TestFolderPickerPostsAddThenScan()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(0, true);
	SkipBoot(ctx);
	OpenLibrary(ctx);
	Tap(ctx, &Input::right);
	CHECK(ctx.model.FocusIdForTest() == "empty:add-folder");
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::FolderPicker);
	Tap(ctx, &Input::cross); // Internal storage.
	CHECK(!ctx.backend.browsed.empty() && ctx.backend.browsed.back().find("/data/caliza") == 0);
	CHECK(ctx.model.FocusIdForTest() == "picker:use-current");
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Library);
	CHECK(Posted(ctx, CommandType::AddLibraryFolder));
	ctx.backend.PumpAll();
	Step(ctx);
	CHECK(Posted(ctx, CommandType::ScanSource));
}

void TestUsbLibraryShowsGamesAfterAddingFolder()
{
	Ctx ctx;
	auto& snapshot = ctx.backend.snap;
	snapshot = MakeSnapshot(0, true);
	snapshot.volumes[0].id.clear();
	snapshot.volumes[1].id.clear();
	SkipBoot(ctx);
	OpenLibrary(ctx);
	CHECK(ctx.model.FocusIdForTest() == "empty:add-folder");

	Tap(ctx, &Input::cross);
	Tap(ctx, &Input::down); // USB drive
	Tap(ctx, &Input::cross);
	Tap(ctx, &Input::down); // Parent
	Tap(ctx, &Input::down); // ps2
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.FocusIdForTest() == "picker:use-current");
	Tap(ctx, &Input::cross); // Use this folder
	CHECK(ctx.backend.posted.back().path == "/mnt/usb0/ps2");
	ctx.backend.PumpAll();
	Step(ctx);
	CHECK(Posted(ctx, CommandType::ScanSource));

	for (int i = 0; i < 6; i++)
	{
		GameEntry game = MakeGame("usb" + std::to_string(i), "USB game", snapshot.sources.back().id.c_str());
		game.path = "/mnt/usb0/ps2/" + game.id + ".chd";
		snapshot.games.push_back(game);
	}
	Step(ctx);
	CHECK(ctx.model.BuildView().tiles.size() == 6);
	CHECK(ctx.model.FocusIdForTest() == "game:usb0");

	Tap(ctx, &Input::r2);
	Tap(ctx, &Input::r2); // Recent
	Tap(ctx, &Input::r2); // Internal
	CHECK(ctx.model.BuildView().tiles.empty());
	Tap(ctx, &Input::r2); // USB, without a platform volume ID
	CHECK(ctx.model.BuildView().tiles.size() == 6);

	snapshot.games.front().hidden = true;
	Step(ctx);
	CHECK(ctx.model.BuildView().tiles.size() == 5);
	SettingItem hidden;
	hidden.id = "shelf-global.show-hidden-games";
	hidden.value = "true";
	snapshot.settings.push_back({"shelf-global", "Library", {hidden}});
	Step(ctx);
	const auto view = ctx.model.BuildView();
	CHECK(view.tiles.size() == 6 && view.tiles.front().hidden);
}

void TestMemoryCardsReturnToGameDetail()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	SkipBoot(ctx);
	OpenLibrary(ctx);
	Tap(ctx, &Input::square);
	CHECK(ctx.model.screen() == Screen::GameDetail);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "detail:memory");
	Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "detail:patches");
	Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "detail:textures");
	Tap(ctx, &Input::up);
	Tap(ctx, &Input::up);
	CHECK(ctx.model.FocusIdForTest() == "detail:memory");
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::MemoryCards);
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::GameDetail);
	CHECK(ctx.model.FocusIdForTest() == "detail:memory");
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::Library);
	CHECK(ctx.model.FocusIdForTest() == "game:g0");
}

void TestTexturePacksUseStableIdsAndConfirmRemoval()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	ctx.backend.snap.games[0].serial = "SLUS-20776";
	auto& packs = ctx.backend.snap.texture_packs;
	packs.catalog = TexturePacks::Catalog::Ready;
	packs.entries = {{"standard", "Standard", "", "", "", 0}, {"high", "High resolution", "", "", "", 0}};
	SkipBoot(ctx);
	OpenLibrary(ctx);
	Tap(ctx, &Input::right);
	Tap(ctx, &Input::square);
	for (int i = 0; i < 4; i++)
		Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::TexturePacks);
	ctx.backend.PumpAll();
	Step(ctx);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.BuildView().dialog.title == "High resolution");
	std::swap(packs.entries[0], packs.entries[1]);
	ctx.backend.Bump();
	Step(ctx);
	Tap(ctx, &Input::right);
	Tap(ctx, &Input::cross);
	CHECK(ctx.backend.posted.back().type == CommandType::DownloadTexturePack);
	CHECK(ctx.backend.posted.back().value == "high");
	Tap(ctx, &Input::up);
	Tap(ctx, &Input::up);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::FolderPicker);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.BuildView().picker.rows.size() == 3); // parent, folder and ZIP
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::TexturePacks);
	CHECK(ctx.backend.posted.back().type == CommandType::ImportTexturePack);
	CHECK(ctx.backend.posted.back().path == "/mnt/usb0/HD.ZIP");
	packs.installed = packs.removable = true;
	packs.installed_name = "High resolution";
	ctx.backend.Bump();
	Step(ctx);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.FocusIdForTest() == "dialog:cancel");
	Tap(ctx, &Input::cross);
	CHECK(!Posted(ctx, CommandType::DeleteTexturePack));
	Tap(ctx, &Input::cross);
	Tap(ctx, &Input::right);
	Tap(ctx, &Input::cross);
	CHECK(ctx.backend.posted.back().type == CommandType::DeleteTexturePack);
}

void TestPauseReturnConfirmationDefaultsToCancel()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	ctx.backend.snap.vm.state = VmState::Paused;
	ctx.backend.snap.vm.title = "Alpha One";
	ctx.backend.snap.vm.can_save = true;
	SkipBoot(ctx);
	Tap(ctx, &Input::options);
	CHECK(ctx.model.screen() == Screen::PauseOverlay);
	for (int i = 0; i < 4; i++)
		Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "pause:return");
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.FocusIdForTest() == "dialog:cancel");
	Tap(ctx, &Input::cross);
	CHECK(!Posted(ctx, CommandType::ReturnToLibrary));
	Tap(ctx, &Input::cross);
	Tap(ctx, &Input::right);
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::ReturnToLibrary));
}

void TestAccessibilityCommandsUseContractPayload()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	SkipBoot(ctx);
	for (int i = 0; i < 4; i++)
		Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Accessibility);
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::SetAccessibility));
	CHECK(ctx.backend.posted.back().id == "text_scale");
	CHECK(ctx.backend.posted.back().number == 125);
	ctx.backend.PumpAll();
	Step(ctx);
	CHECK(ctx.backend.snap.accessibility.text_scale_percent == 125);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.backend.posted.back().id == "high_contrast");
	CHECK(ctx.backend.posted.back().number == 1);
}

void TestFirstRunPauseTriggerChooser()
{
	// 1. When pause_trigger_chosen is false, launching a game opens the chooser pre-selected on L3 + R3.
	{
		Ctx ctx;
		ctx.backend.snap = MakeSnapshot(2, true);
		ctx.backend.snap.continue_valid = true;
		ctx.backend.snap.continue_game_id = "game-0";
		ctx.backend.snap.pause_trigger_chosen = false;
		SkipBoot(ctx);
		CHECK(ctx.model.screen() == Screen::Home);
		// Press Cross on Continue -> opens PauseTriggerSetup instead of launching immediately.
		Tap(ctx, &Input::cross);
		CHECK(ctx.model.screen() == Screen::PauseTriggerSetup);
		CHECK(!Posted(ctx, CommandType::LaunchGame));
		const UiView view = ctx.model.BuildView();
		CHECK(view.items.size() == 6);
		CHECK(ctx.model.FocusIdForTest() == "pause-setup:l3_r3");
		if (view.items.size() == 6)
		{
			CHECK(view.items[0].id == "l3_r3" && view.items[0].value == "Recommended");
			CHECK(view.items[1].id == "touchpad" && view.items[1].destructive);
			CHECK(view.items[1].detail.find("Touchpad acts as PS2 Select") != std::string::npos);
			CHECK(view.items[5].id == "options_hold" && view.items[5].destructive);
		}

		// Circle cancels without saving or launching.
		Tap(ctx, &Input::circle);
		CHECK(ctx.model.screen() == Screen::Home);
		CHECK(!Posted(ctx, CommandType::SetSetting));
		CHECK(!Posted(ctx, CommandType::LaunchGame));

		// Re-open chooser and confirm default L3 + R3 -> saves Caliza/PauseTrigger=l3_r3 then launches.
		Tap(ctx, &Input::cross);
		CHECK(ctx.model.screen() == Screen::PauseTriggerSetup);
		Tap(ctx, &Input::cross);
		CHECK(ctx.model.screen() == Screen::Home);
		CHECK(ctx.backend.posted.size() >= 2);
		if (ctx.backend.posted.size() >= 2)
		{
			const Command& set_cmd = ctx.backend.posted[ctx.backend.posted.size() - 2];
			const Command& launch_cmd = ctx.backend.posted.back();
			CHECK(set_cmd.type == CommandType::SetSetting && set_cmd.id == "buttons.pause-trigger" && set_cmd.value == "l3_r3");
			CHECK(launch_cmd.type == CommandType::LaunchGame && launch_cmd.id == "game-0");
		}
	}

	// 2. Picking Touchpad click shows the PS2 Select warning dialog offering auto-remap of R3 -> Select.
	{
		Ctx ctx;
		ctx.backend.snap = MakeSnapshot(2, true);
		ctx.backend.snap.continue_valid = true;
		ctx.backend.snap.continue_game_id = "game-0";
		ctx.backend.snap.pause_trigger_chosen = false;
		SkipBoot(ctx);
		Tap(ctx, &Input::cross);
		CHECK(ctx.model.screen() == Screen::PauseTriggerSetup);
		Tap(ctx, &Input::down); // focus Touchpad click
		CHECK(ctx.model.FocusIdForTest() == "pause-setup:touchpad");
		Tap(ctx, &Input::cross);
		const UiView dlg = ctx.model.BuildView();
		CHECK(dlg.dialog.open);
		CHECK(dlg.dialog.body.find("Touchpad acts as PS2 Select") != std::string::npos);
		CHECK(dlg.dialog.cancel_label == "Keep Touchpad only");
		CHECK(dlg.dialog.confirm_label == "Map R3 to Select");

		// Circle closes dialog and returns to chooser without posting anything.
		Tap(ctx, &Input::circle);
		CHECK(!ctx.model.BuildView().dialog.open);
		CHECK(ctx.model.screen() == Screen::PauseTriggerSetup);
		CHECK(!Posted(ctx, CommandType::SetSetting));

		// Re-open dialog, choose "Map R3 to Select" (option 1) -> sets PauseTrigger, maps R3 to Select, launches.
		Tap(ctx, &Input::cross);
		Tap(ctx, &Input::right);
		Tap(ctx, &Input::cross);
		CHECK(ctx.backend.posted.size() == 3);
		if (ctx.backend.posted.size() == 3)
		{
			CHECK(ctx.backend.posted[0].type == CommandType::SetSetting && ctx.backend.posted[0].id == "buttons.pause-trigger" &&
				ctx.backend.posted[0].value == "touchpad");
			CHECK(ctx.backend.posted[1].type == CommandType::SetSetting && ctx.backend.posted[1].id == "buttons.button-r3" &&
				ctx.backend.posted[1].value == "Select");
			CHECK(ctx.backend.posted[2].type == CommandType::LaunchGame && ctx.backend.posted[2].id == "game-0");
		}
	}

	// 3. Picking Touchpad click -> "Keep Touchpad only" (option 0) sets PauseTrigger without remapping R3.
	{
		Ctx ctx;
		ctx.backend.snap = MakeSnapshot(2, true);
		ctx.backend.snap.continue_valid = true;
		ctx.backend.snap.continue_game_id = "game-0";
		ctx.backend.snap.pause_trigger_chosen = false;
		SkipBoot(ctx);
		Tap(ctx, &Input::cross);
		Tap(ctx, &Input::down);
		Tap(ctx, &Input::cross);
		Tap(ctx, &Input::cross); // option 0: Keep Touchpad only
		CHECK(ctx.backend.posted.size() == 2);
		if (ctx.backend.posted.size() == 2)
		{
			CHECK(ctx.backend.posted[0].type == CommandType::SetSetting && ctx.backend.posted[0].id == "buttons.pause-trigger" &&
				ctx.backend.posted[0].value == "touchpad");
			CHECK(ctx.backend.posted[1].type == CommandType::LaunchGame);
		}
	}
}

void TestSettingsChoiceAndNestedBack()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	SkipBoot(ctx);
	for (int i = 0; i < 2; i++)
		Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Settings);
	Tap(ctx, &Input::right);
	CHECK(ctx.model.FocusIdForTest() == "setting:resolution");
	Tap(ctx, &Input::right);
	CHECK(Posted(ctx, CommandType::SetSetting));
	CHECK(ctx.backend.posted.back().id == "resolution");
	CHECK(ctx.backend.posted.back().value == "2x");
	auto& row = ctx.backend.snap.settings.front().items.front();
	row.choices.clear();
	for (int i = 0; i < 1000; ++i)
		row.choices.push_back({std::to_string(i), "Disc " + std::to_string(i)});
	row.value = "999";
	Step(ctx);
	const auto long_list = ctx.model.BuildView();
	CHECK(long_list.items.front().options.empty());
	CHECK(long_list.items.front().option_count == 1000);
	CHECK(long_list.items.front().option_index == 999);
	CHECK(long_list.items.front().value == "Disc 999");
	Tap(ctx, &Input::right);
	CHECK(ctx.backend.posted.back().value == "0");
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.FocusIdForTest() == "setting-category:display");
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::Home);
}

void TestCoverActionsPostDownloadCovers()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	SkipBoot(ctx);
	OpenLibrary(ctx);
	Tap(ctx, &Input::square);
	CHECK(ctx.model.screen() == Screen::GameDetail);
	for (int i = 0; i < 5; i++)
		Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "detail:covers");
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::DownloadCovers));
	if (!ctx.backend.posted.empty())
		CHECK(ctx.backend.posted.back().id == "g0");

	ctx.backend.posted.clear();
	SettingItem dl_action;
	dl_action.id = "library.download-covers";
	dl_action.label = "Download missing covers";
	dl_action.kind = SettingKind::Action;
	ctx.backend.snap.settings.push_back({"shelf-global", "Library", {dl_action}});
	ctx.backend.snap.revision++;
	Step(ctx);
	Tap(ctx, &Input::circle);
	Tap(ctx, &Input::circle);
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::Home);
	for (int i = 0; i < 2; i++)
		Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Settings);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::right);
	CHECK(ctx.model.FocusIdForTest() == "setting:library.download-covers");
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::DownloadCovers));
	if (!ctx.backend.posted.empty())
		CHECK(ctx.backend.posted.back().id.empty());
}

void TestPatchesScreenAndSimpleAdvancedSettings()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	ctx.backend.snap.games[0].serial = "SLUS-20776";
	ctx.backend.snap.game_patches = {
		{"60 FPS", "Doubles frame rate", "SLUS-20776.pnach", false, false},
		{"Infinite health", "Cheat code", "SLUS-20776.pnach", true, true},
	};
	SkipBoot(ctx);
	OpenLibrary(ctx);
	Tap(ctx, &Input::right);
	Tap(ctx, &Input::square);
	for (int i = 0; i < 3; i++)
		Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "detail:patches");
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Patches);
	ctx.backend.PumpAll();
	Step(ctx);
	CHECK(ctx.model.FocusIdForTest() == "patch:fetch");
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::FetchOnlinePatches));
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::SetSetting));
	CHECK(ctx.backend.posted.back().value == "patch+ 60 FPS");
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.backend.posted.back().value == "cheat- Infinite health");
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::GameDetail);

	// Full schema projection triggers Simple/Advanced split.
	ctx.backend.snap.settings = {
		{"display", "Display", {
			{"display.upscale-multiplier", "Resolution", "1", "", SettingKind::Choice, {{"1", "1x"}, {"2", "2x"}}, false, false, false, true},
			{"display.vsync", "VSync", "true", "", SettingKind::Toggle, {{"false", "Off"}, {"true", "On"}}, false, false, false, true},
		}},
		{"hardware-fixes", "Hardware fixes", {
			{"hardware-fixes.user-hacks", "Manual hardware fixes", "false", "", SettingKind::Toggle, {{"false", "Off"}, {"true", "On"}}, false, false, false, true},
		}},
		{"patches", "Patches", {
			{"patches.enabled", "Enabled patch group", "", "", SettingKind::Choice, {}, false, false, false, true},
		}},
		{"cheats", "Cheats", {
			{"cheats.enabled", "Enabled cheat group", "", "", SettingKind::Choice, {}, false, false, false, true},
		}},
	};
	ctx.backend.Bump();
	Step(ctx);
	Tap(ctx, &Input::circle);
	Tap(ctx, &Input::circle);
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::Home);
	for (int i = 0; i < 2; i++)
		Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Settings);
	const UiView simple_view = ctx.model.BuildView();
	CHECK(simple_view.rail.size() == 3); // simple-display + simple-folders + __advanced
	CHECK(simple_view.rail.back().id == "__advanced");
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	const UiView adv_view = ctx.model.BuildView();
	CHECK(adv_view.rail.size() == 3); // __simple + display + hardware-fixes
	CHECK(adv_view.rail.front().id == "__simple");
	for (const UiEntry& item : adv_view.items)
		CHECK(item.id != "setting:Patches/Enable" && item.id != "setting:Cheats/Enable");
}

void TestResumeAutosaveAndFavorites()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	ctx.backend.snap.games[0].autosave_path = "/data/caliza/savestates/SLUS-20776 (12345678).resume.p2s";
	ctx.backend.snap.games[0].playtime_minutes = 95;
	ctx.backend.snap.games[0].save_state_count = 3;
	SkipBoot(ctx);
	OpenLibrary(ctx);
	const UiView lib_view = ctx.model.BuildView();
	CHECK(lib_view.tiles[0].meta.find("1h 35m played") != std::string::npos);
	CHECK(lib_view.tiles[0].meta.find("3 saves") != std::string::npos);
	Tap(ctx, &Input::square);
	CHECK(ctx.model.screen() == Screen::GameDetail);
	CHECK(ctx.model.FocusIdForTest() == "detail:resume-autosave");
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::LaunchGame));
	CHECK(ctx.backend.posted.back().value == "state=/data/caliza/savestates/SLUS-20776 (12345678).resume.p2s");
	for (int i = 0; i < 7; i++)
		Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "detail:favorite");
	Tap(ctx, &Input::cross);
	CHECK(Posted(ctx, CommandType::ToggleFavorite));
	ctx.backend.snap.games[0].favorite = true;
	ctx.backend.Bump();
	Step(ctx);
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::Library);
	Tap(ctx, &Input::r2); // Favorites filter
	CHECK(ctx.model.BuildView().tiles.size() == 1);
}


void TestLibraryFocusSurvivesTransientEmptyStates()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(8, true);
	SkipBoot(ctx);
	OpenLibrary(ctx);
	for (int i = 0; i < 4; i++)
		Tap(ctx, &Input::right);
	const std::string focused_game = ctx.model.FocusIdForTest().substr(std::string("game:").size());
	for (GameEntry& game : ctx.backend.snap.games)
		if (game.id == focused_game)
			game.favorite = true;
	ctx.backend.Bump();
	Step(ctx);
	Tap(ctx, &Input::r2);
	CHECK(ctx.model.FocusIdForTest() == "game:" + focused_game);
	for (GameEntry& game : ctx.backend.snap.games)
		game.favorite = false;
	ctx.backend.Bump();
	Step(ctx);
	CHECK(ctx.model.BuildView().tiles.empty());
	for (GameEntry& game : ctx.backend.snap.games)
		if (game.id == focused_game)
			game.favorite = true;
	ctx.backend.Bump();
	Step(ctx);
	CHECK(ctx.model.BuildView().tiles.size() == 1);
	CHECK(ctx.model.FocusIdForTest() == "game:" + focused_game);

	Tap(ctx, &Input::l2);
	Tap(ctx, &Input::right);
	Tap(ctx, &Input::right);
	const std::string search_focus = ctx.model.FocusIdForTest();
	CHECK(search_focus != "game:" + ctx.model.BuildView().tiles.front().id);
	Tap(ctx, &Input::triangle);
	TypeKeyboardText(ctx, "zz");
	Tap(ctx, &Input::triangle);
	CHECK(ctx.model.BuildView().tiles.empty());
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "empty:clear-search");
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.FocusIdForTest() == search_focus);
}

void TestGameDetailFocusTracksActionWhenAutosaveAppears()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(2, true);
	SkipBoot(ctx);
	OpenLibrary(ctx);
	Tap(ctx, &Input::square);
	CHECK(ctx.model.FocusIdForTest() == "detail:play");
	ctx.backend.snap.games[0].autosave_path = "/data/caliza/savestates/auto.resume.p2s";
	ctx.backend.Bump();
	Step(ctx);
	CHECK(ctx.model.FocusIdForTest() == "detail:play");

	for (int i = 0; i < 6; i++)
		Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "detail:favorite");
	ctx.backend.snap.games[0].autosave_path.clear();
	ctx.backend.Bump();
	Step(ctx);
	CHECK(ctx.model.FocusIdForTest() == "detail:favorite");
	ctx.backend.snap.games[0].autosave_path = "/data/caliza/savestates/auto.resume.p2s";
	ctx.backend.Bump();
	Step(ctx);
	CHECK(ctx.model.FocusIdForTest() == "detail:favorite");
}

void TestPatchesDoNotRedownloadWhileBusyAndClampFocus()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(1, true);
	ctx.backend.snap.games[0].serial = "SLUS-20776";
	SkipBoot(ctx);
	OpenLibrary(ctx);
	Tap(ctx, &Input::square);
	for (int i = 0; i < 3; i++)
		Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Patches);
	ctx.backend.PumpAll();
	Step(ctx);
	OperationStatus operation;
	operation.id = "online-patches:SLUS-20776";
	operation.game_id = "SLUS-20776";
	operation.state = OperationState::Running;
	operation.progress = 0.25f;
	ctx.backend.snap.operations.push_back(operation);
	ctx.backend.Bump();
	Step(ctx);
	const size_t posts_before = ctx.backend.posted.size();
	Tap(ctx, &Input::cross);
	CHECK(ctx.backend.posted.size() == posts_before);

	ctx.backend.snap.game_patches = {
		{"Wide screen", "", "a.pnach", false, false},
		{"Infinite health", "", "a.pnach", true, false},
	};
	ctx.backend.Bump();
	Step(ctx);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "patch:cheat:Infinite health");
	ctx.backend.snap.game_patches.clear();
	ctx.backend.Bump();
	Step(ctx);
	CHECK(ctx.model.FocusIdForTest() == "patch:fetch");
	Tap(ctx, &Input::up);
	CHECK(ctx.model.FocusIdForTest() == "patch:fetch");
}

void TestPickerParentRestoresVolumeFocusAtRoot()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(0, true);
	SkipBoot(ctx);
	OpenLibrary(ctx);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::FolderPicker);
	Tap(ctx, &Input::down);
	CHECK(ctx.model.FocusIdForTest() == "picker:volume:usb0");
	Tap(ctx, &Input::cross);
	CHECK(!ctx.backend.browsed.empty() && ctx.backend.browsed.back().find("/mnt/usb0|") == 0);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.FocusIdForTest() == "picker:volume:usb0");
}

void TestSimpleSettingsAddFolderReturnsToSameSettingsRow()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(1, true);
	ctx.backend.snap.settings = {
		{"display", "Display", {
			{"display.upscale-multiplier", "Resolution", "1", "", SettingKind::Choice, {{"1", "1x"}, {"2", "2x"}}, false, false, false, true},
		}},
		{"folders", "Folders", {
			{"folders.more-game-folders", "More game folders", "", "", SettingKind::Text, {}, false, true, false, false},
			{"folders.covers-dir", "Covers folder", "", "", SettingKind::Text, {}, false, false, false, false},
		}},
	};
	SkipBoot(ctx);
	for (int i = 0; i < 2; i++)
		Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Settings);
	Tap(ctx, &Input::down);
	Tap(ctx, &Input::right);
	CHECK(ctx.model.FocusIdForTest() == "setting:folders.add-folder");
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::FolderPicker);
	Tap(ctx, &Input::circle);
	CHECK(ctx.model.screen() == Screen::Settings);
	CHECK(ctx.model.FocusIdForTest() == "setting:folders.add-folder");
}


void TestRendererAwareSimpleSettingsAndFixedSoftwareResolution()
{
	Ctx ctx;
	ctx.backend.snap = MakeSnapshot(1, true);
	ctx.backend.snap.settings = {
		{"display", "Display", {
			{"display.upscale-multiplier", "Internal resolution", "1", "", SettingKind::Choice, {{"1", "1x Native"}}, false, false, false, true},
			{"display.vsync", "VSync", "true", "", SettingKind::Toggle, {{"false", "Off"}, {"true", "On"}}, false, false, false, true},
		}},
		{"graphics", "Graphics", {
			{"graphics.renderer", "Renderer", "Software", "", SettingKind::Choice, {{"Hardware", "Hardware"}, {"paraLLEl", "paraLLEl-GS"}, {"Software", "Software"}}, false, true, false, true},
			{"graphics.filter", "Texture filtering", "2", "", SettingKind::Choice, {{"2", "PS2"}}, false, false, false, true},
		}},
	};
	SkipBoot(ctx);
	for (int i = 0; i < 2; i++)
		Tap(ctx, &Input::down);
	Tap(ctx, &Input::cross);
	CHECK(ctx.model.screen() == Screen::Settings);
	const UiView simple = ctx.model.BuildView();
	CHECK(std::any_of(simple.rail.begin(), simple.rail.end(), [](const UiEntry& entry) { return entry.id == "graphics"; }));
	CHECK(!simple.items.empty() && simple.items.front().id == "display.upscale-multiplier");
	CHECK(simple.items.front().options.size() == 1);

	Tap(ctx, &Input::right); // enter the first row
	const size_t commands_before = ctx.backend.posted.size();
	Tap(ctx, &Input::right);
	Tap(ctx, &Input::cross);
	size_t setting_posts = 0;
	for (size_t i = commands_before; i < ctx.backend.posted.size(); i++)
		if (ctx.backend.posted[i].type == CommandType::SetSetting)
			setting_posts++;
	CHECK(setting_posts == 0); // the software renderer's fixed 1x row is informational, not cyclable
}

} // namespace

int main()
{
	TestComputerAccess();
	TestBootFirstRunAndPickerRestore();
	TestContinueOnlyWhenValid();
	TestLargeLibraryWindows();
	TestImageWarningBeforePlay();
	TestLibraryGridEdgesAndFocusRestore();
	TestKeyboardSearchAndFocusRestore();
	TestDestructiveResetDefaultsToCancel();
	TestFolderPickerPostsAddThenScan();
	TestUsbLibraryShowsGamesAfterAddingFolder();
	TestMemoryCardsReturnToGameDetail();
	TestTexturePacksUseStableIdsAndConfirmRemoval();
	TestPauseReturnConfirmationDefaultsToCancel();
	TestFirstRunPauseTriggerChooser();
	TestAccessibilityCommandsUseContractPayload();
	TestSettingsChoiceAndNestedBack();
	TestCoverActionsPostDownloadCovers();
	TestPatchesScreenAndSimpleAdvancedSettings();
	TestResumeAutosaveAndFavorites();
	TestLibraryFocusSurvivesTransientEmptyStates();
	TestGameDetailFocusTracksActionWhenAutosaveAppears();
	TestPatchesDoNotRedownloadWhileBusyAndClampFocus();
	TestPickerParentRestoresVolumeFocusAtRoot();
	TestSimpleSettingsAddFolderReturnsToSameSettingsRow();
	TestRendererAwareSimpleSettingsAndFixedSoftwareResolution();
	if (g_failures)
	{
		std::fprintf(stderr, "%d UI model test failure(s)\n", g_failures);
		return 1;
	}
	std::puts("UI model tests passed");
	return 0;
}
