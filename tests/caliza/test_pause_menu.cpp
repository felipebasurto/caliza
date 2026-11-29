// Focused host tests for the runtime pause menu model: four actions, slot-1 save/load,
// destructive confirmation with cancel first, input re-synchronisation, command events and
// the pause-timeout failure mode. Uses a fake command sink; no VM is tested here.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "../../caliza/core/pause_menu.h"

#include <cstdio>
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

struct FakeSink : PauseMenuBackend
{
	std::vector<Command> posted;
	CommandId next = 1;

	CommandId Post(const Command& command) override
	{
		posted.push_back(command);
		return next++;
	}

	bool LastIs(CommandType type) const
	{
		return !posted.empty() && posted.back().type == type;
	}
};

VmStatus RunningVm()
{
	VmStatus vm;
	vm.state = VmState::Running;
	vm.title = "Demo Game";
	vm.can_save = true;
	vm.can_load = true;
	return vm;
}

VmStatus PausedVm()
{
	VmStatus vm = RunningVm();
	vm.state = VmState::Paused;
	return vm;
}

std::vector<PauseSlotInfo> SlotOneOccupied()
{
	std::vector<PauseSlotInfo> slots;
	for (int s = 1; s <= PauseMenu::kMaxSlots; s++)
		slots.push_back({s, s == 1, false, false, s == 1 ? "Saved" : "", ""});
	slots.push_back({-1, false, false, false, "", ""});
	return slots;
}

CommandEvent Event(CommandType type, CommandStatus status, const std::string& message = "")
{
	CommandEvent event;
	event.type = type;
	event.status = status;
	event.message = message;
	return event;
}

// One tick with the given input levels held (and released afterwards when releases is set).
void Tick(PauseMenu& menu, const VmStatus& vm, const Input& input, double dt = 0.016,
	const std::vector<CommandEvent>& events = {})
{
	menu.Tick(vm, events, input, dt);
}

void Press(PauseMenu& menu, const VmStatus& vm, bool Input::* button)
{
	Input down;
	down.*button = true;
	Tick(menu, vm, down);
	Tick(menu, vm, Input());
}

// The real flow: the menu always opens while the vm is running, then the pause lands. `vm` is
// the status after that transition.
bool Opened(PauseMenu& menu, FakeSink& sink, const VmStatus& vm)
{
	menu.Open(vm.title);
	// The opening press is still held, then released: no edge may fire from it.
	Input held;
	held.options = true;
	const VmStatus running = RunningVm();
	Tick(menu, running, held);
	Tick(menu, running, Input());
	Tick(menu, vm, Input());
	return menu.IsOpen() && !sink.posted.empty();
}
} // namespace

int main()
{
	// Opening posts PauseVm once, and the still-held opening button neither closes the menu nor acts.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		VmStatus vm = RunningVm();
		CHECK(Opened(menu, sink, vm));
		CHECK(sink.posted.size() == 1);
		CHECK(sink.posted[0].type == CommandType::PauseVm);
		CHECK(menu.IsOpen());
		PauseMenuView view = menu.BuildView();
		CHECK(view.open);
		CHECK(view.rows.size() == 9);
		CHECK(view.rows[0].id == "resume" && view.rows[0].focused);
		CHECK(view.rows[1].id == "save" && !view.rows[1].disabled);
		CHECK(view.rows[2].id == "load" && view.rows[2].disabled);
		CHECK(view.rows[3].id == "slots");
		CHECK(view.rows[4].id == "quick_settings");
		CHECK(view.rows[5].id == "smart_tune");
		CHECK(view.rows[6].id == "fast_forward");
		CHECK(view.rows[7].id == "restart" && view.rows[7].destructive);
		CHECK(view.rows[8].id == "return" && view.rows[8].destructive);
		CHECK(view.subtitle == "Pausing");
		vm = PausedVm();
		Tick(menu, vm, Input());
		view = menu.BuildView();
		CHECK(view.subtitle == "Paused");
	}

	// Navigation clamps at both ends.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::up);
		CHECK(menu.FocusIndexForTest() == 0);
		Press(menu, vm, &Input::down);
		CHECK(menu.FocusIndexForTest() == 1);
		for (int i = 0; i < 10; i++)
			Press(menu, vm, &Input::down);
		CHECK(menu.FocusIndexForTest() == 8);
	}

	// Save posts slot 1 and keeps the overlay open; its completion event becomes a toast.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::cross);
		CHECK(sink.LastIs(CommandType::SaveState));
		CHECK(sink.posted.back().number == 1);
		CHECK(menu.IsOpen());
		Tick(menu, vm, Input(), 0.016, {Event(CommandType::SaveState, CommandStatus::Succeeded, "State saved")});
		CHECK(menu.BuildView().toast == "State saved");
	}

	// Save is disabled without can_save.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		VmStatus vm = PausedVm();
		vm.can_save = false;
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::down);
		const size_t before = sink.posted.size();
		Press(menu, vm, &Input::cross);
		CHECK(sink.posted.size() == before);
		CHECK(menu.BuildView().rows[1].disabled);
		CHECK(menu.BuildView().rows[1].detail == "Unavailable right now");
	}

	// Without scanned slot metadata, slot 1 is not optimistically treated as occupied.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::down);
		const size_t before = sink.posted.size();
		Press(menu, vm, &Input::cross);
		CHECK(sink.posted.size() == before);
		CHECK(menu.BuildView().rows[2].disabled);
	}

	// Load posts slot 1; success closes the overlay and resumes, failure stays open.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		menu.SetSlots(SlotOneOccupied());
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::cross);
		CHECK(sink.LastIs(CommandType::LoadState));
		CHECK(sink.posted.back().number == 1);
		Tick(menu, vm, Input(), 0.016, {Event(CommandType::LoadState, CommandStatus::Failed, "No state in slot 1")});
		CHECK(menu.IsOpen());
		CHECK(menu.BuildView().toast == "No state in slot 1");
		Tick(menu, vm, Input(), 0.016, {Event(CommandType::LoadState, CommandStatus::Succeeded, "State loaded")});
		CHECK(!menu.IsOpen());
		CHECK(sink.LastIs(CommandType::ResumeVm));
	}

	// Resume posts ResumeVm and closes; circle closes with a resume as well.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::cross);
		CHECK(!menu.IsOpen());
		CHECK(sink.LastIs(CommandType::ResumeVm));
	}
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::circle);
		CHECK(!menu.IsOpen());
		CHECK(sink.LastIs(CommandType::ResumeVm));
	}

	// Inline Left/Right switches active slot 1..10 on Quick Save, and Save States gallery supports Save/Load/Delete.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		std::vector<PauseSlotInfo> slots;
		for (int s = 1; s <= PauseMenu::kMaxSlots; s++)
			slots.push_back({s, s == 2, false, false, s == 2 ? "Nov 29 · 20:10" : "", s == 2 ? "/tmp/s2.thumb" : ""});
		slots.push_back({-1, true, false, false, "Nov 29 · 20:05", ""});
		menu.SetSlots(slots);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::down); // Quick save
		Press(menu, vm, &Input::right); // Slot 2
		CHECK(menu.ActiveSlotForTest() == 2);
		Press(menu, vm, &Input::cross);
		CHECK(sink.LastIs(CommandType::SaveState));
		CHECK(sink.posted.back().number == 2);
		Press(menu, vm, &Input::down); // Quick load (Slot 2)
		Press(menu, vm, &Input::down); // Save states gallery
		Press(menu, vm, &Input::cross);
		CHECK(menu.InSaveStatesForTest());
		const PauseMenuView gview = menu.BuildView();
		CHECK(gview.in_save_states);
		CHECK(gview.rows.size() == 11);
		CHECK(gview.preview_slot == 2 && gview.preview_occupied && gview.preview_thumb_path == "/tmp/s2.thumb");
		// L1 toggles lock on Slot 2; locked slot blocks Delete and Quick Save overwrite.
		Press(menu, vm, &Input::l1);
		CHECK(sink.LastIs(CommandType::ToggleSlotLock) && sink.posted.back().number == 2);
		slots[1].locked = true;
		slots[1].latest = true;
		menu.SetSlots(slots);
		const PauseMenuView locked_view = menu.BuildView();
		CHECK(locked_view.preview_locked && locked_view.preview_latest);
		const size_t before_locked_del = sink.posted.size();
		Press(menu, vm, &Input::triangle);
		CHECK(!menu.BuildView().dialog_open && sink.posted.size() == before_locked_del);
		slots[1].locked = false;
		menu.SetSlots(slots);
		// Triangle opens Cancel-first delete confirmation for unlocked Slot 2.
		Press(menu, vm, &Input::triangle);
		CHECK(menu.BuildView().dialog_open && menu.BuildView().dialog_focus == 0);
		Press(menu, vm, &Input::right);
		Press(menu, vm, &Input::cross);
		CHECK(sink.LastIs(CommandType::DeleteSaveState) && sink.posted.back().number == 2);
		// Square loads Slot 2.
		Press(menu, vm, &Input::square);
		CHECK(sink.LastIs(CommandType::LoadState) && sink.posted.back().number == 2);
		Press(menu, vm, &Input::circle);
		CHECK(!menu.InSaveStatesForTest());
	}

	// Quick settings sub-page cycles live settings and returns cleanly to main pause menu.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		for (int i = 0; i < 4; i++)
			Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::cross);
		CHECK(menu.InQuickSettingsForTest());
		CHECK(menu.BuildView().rows.size() == 7);
		Press(menu, vm, &Input::right);
		CHECK(sink.LastIs(CommandType::SetSetting));
		CHECK(sink.posted.back().id == "upscale_multiplier");
		CHECK(sink.posted.back().value == "2");
		for (int i = 0; i < 6; i++)
			Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::right);
		CHECK(sink.posted.back().id == "@cpu_mode");
		CHECK(sink.posted.back().value == "fast");
		Press(menu, vm, &Input::circle);
		CHECK(!menu.InQuickSettingsForTest());
		CHECK(menu.IsOpen());
	}

	// Auto-tune posts LaunchSmartTune and resumes gameplay immediately.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		for (int i = 0; i < 5; i++)
			Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::cross);
		CHECK(!menu.IsOpen());
		bool saw_tune = false, saw_resume = false;
		for (const Command& c : sink.posted)
		{
			if (c.type == CommandType::LaunchSmartTune) saw_tune = true;
			if (c.type == CommandType::ResumeVm) saw_resume = true;
		}
		CHECK(saw_tune && saw_resume);
	}

	// Fast forward toggles live; Restart game requires Cancel-first confirmation.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		for (int i = 0; i < 6; i++)
			Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::cross);
		CHECK(sink.LastIs(CommandType::ToggleFastForward));
		Press(menu, vm, &Input::down); // Restart game
		Press(menu, vm, &Input::cross);
		CHECK(menu.BuildView().dialog_open && menu.BuildView().dialog_focus == 0);
		Press(menu, vm, &Input::right);
		Press(menu, vm, &Input::cross);
		bool saw_reset = false;
		for (const Command& c : sink.posted)
			if (c.type == CommandType::ResetVm) saw_reset = true;
		CHECK(saw_reset && !menu.IsOpen());
	}

	// Return to library: the dialog opens on cancel, cross there only cancels.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		for (int i = 0; i < 8; i++)
			Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::cross);
		PauseMenuView view = menu.BuildView();
		CHECK(view.dialog_open);
		CHECK(view.dialog_focus == 0);
		CHECK(view.cancel_label == "Cancel");
		// Cross on cancel closes the dialog without posting.
		const size_t before = sink.posted.size();
		Press(menu, vm, &Input::cross);
		CHECK(!menu.BuildView().dialog_open);
		CHECK(sink.posted.size() == before);
		// Reopen, move to confirm, cross posts ReturnToLibrary and closes the overlay without resuming.
		Press(menu, vm, &Input::cross);
		CHECK(menu.BuildView().dialog_open);
		Press(menu, vm, &Input::right);
		CHECK(menu.BuildView().dialog_focus == 1);
		Press(menu, vm, &Input::cross);
		CHECK(sink.LastIs(CommandType::ReturnToLibrary));
		CHECK(!menu.IsOpen());
		CHECK(sink.posted.back().type != CommandType::ResumeVm);
	}

	// A pause that never lands closes the overlay instead of capturing input forever.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = RunningVm(); // never becomes paused
		CHECK(Opened(menu, sink, vm));
		for (int i = 0; i < 200 && menu.IsOpen(); i++)
			Tick(menu, vm, Input(), 0.016);
		CHECK(!menu.IsOpen());
		CHECK(sink.posted.size() == 1); // only the PauseVm; no resume is posted for a pause that never happened
	}

	// A failed PauseVm command event closes the overlay at once.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = RunningVm();
		CHECK(Opened(menu, sink, vm));
		Tick(menu, vm, Input(), 0.016, {Event(CommandType::PauseVm, CommandStatus::Failed, "no vm")});
		CHECK(!menu.IsOpen());
	}

	// The vm stopping underneath the overlay closes it without a resume.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		vm.state = VmState::Stopping;
		const size_t before = sink.posted.size();
		Tick(menu, vm, Input());
		CHECK(!menu.IsOpen());
		CHECK(sink.posted.size() == before);
	}

	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = RunningVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::circle);
		CHECK(!menu.IsOpen());
		CHECK(sink.LastIs(CommandType::ResumeVm));
	}

	{
		FakeSink sink;
		PauseMenu menu(&sink);
		menu.SetSlots(SlotOneOccupied());
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::right);
		CHECK(menu.ActiveSlotForTest() == 2);
		Press(menu, vm, &Input::circle);
		CHECK(!menu.IsOpen());
		menu.Open(vm.title);
		CHECK(menu.ActiveSlotForTest() == 2);
		menu.ResetSession();
		CHECK(menu.ActiveSlotForTest() == 1);
		menu.Open(vm.title);
		Tick(menu, vm, Input());
		CHECK(menu.BuildView().rows[2].disabled);
	}

	{
		FakeSink sink;
		PauseMenu menu(&sink);
		std::vector<PauseSlotInfo> slots = SlotOneOccupied();
		slots[0].locked = true;
		menu.SetSlots(slots);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::down);
		const size_t before = sink.posted.size();
		Press(menu, vm, &Input::cross);
		CHECK(sink.posted.size() == before);
		CHECK(menu.BuildView().toast.find("locked") != std::string::npos);
	}

	// Direction repeat: held down eventually moves again, but not on the first repeat interval.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Input down;
		down.down = true;
		Tick(menu, vm, down, 0.016); // the press edge: row 1
		CHECK(menu.FocusIndexForTest() == 1);
		for (int i = 0; i < 20; i++) // ~0.32 s: past the edge, before the 0.42 s repeat delay
			Tick(menu, vm, down, 0.016);
		CHECK(menu.FocusIndexForTest() == 1);
		for (int i = 0; i < 20; i++) // ~0.64 s total: repeat has fired
			Tick(menu, vm, down, 0.016);
		CHECK(menu.FocusIndexForTest() > 1);
	}

	if (g_failures != 0)
	{
		std::fprintf(stderr, "%d checks failed\n", g_failures);
		return 1;
	}
	std::printf("pause menu tests passed\n");
	return 0;
}
