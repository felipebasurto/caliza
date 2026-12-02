// Focused host tests for the runtime pause menu model: ten rows including multi-disc swap,
// a 10-slot inline picker for save/load, a Save States gallery with lock/delete, Quick Settings,
// Auto-tune, Fast forward, destructive confirmation with cancel first, input re-synchronisation
// (including L1/R1/L2/R2 release gating), command events, early-close ResumeVm safety, and the
// pause-timeout failure mode. Uses a fake command sink; no VM is tested here.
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
	vm.occupied_slots = (1u << 1);
	vm.disc_index = 1;
	vm.disc_count = 1;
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
	// The opening combo buttons (e.g. L1 + combo options) are still held, then released: no edge may fire.
	Input held;
	held.options = true;
	held.l1 = true;
	const VmStatus running = RunningVm();
	Tick(menu, running, held);
	Tick(menu, running, Input());
	Tick(menu, vm, Input());
	return menu.IsOpen() && !sink.posted.empty();
}
} // namespace

int main()
{
	// Opening posts PauseVm once, and the still-held opening buttons neither close the menu nor act.
	// Transitioning Running -> Paused bumps the view revision so the overlay recomposes.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		menu.SetSlots(SlotOneOccupied());
		VmStatus vm = RunningVm();
		CHECK(Opened(menu, sink, vm));
		CHECK(sink.posted.size() == 1);
		CHECK(sink.posted[0].type == CommandType::PauseVm);
		CHECK(menu.IsOpen());
		PauseMenuView view = menu.BuildView();
		CHECK(view.open);
		CHECK(view.rows.size() == 10);
		CHECK(view.rows[0].id == "resume" && view.rows[0].focused);
		CHECK(view.rows[1].id == "save" && !view.rows[1].disabled);
		CHECK(view.rows[2].id == "load" && !view.rows[2].disabled); // slot 1 occupied through scanned metadata
		CHECK(view.rows[3].id == "slots");
		CHECK(view.rows[4].id == "disc" && view.rows[4].disabled);
		CHECK(view.rows[5].id == "quick_settings");
		CHECK(view.rows[6].id == "smart_tune");
		CHECK(view.rows[7].id == "fast_forward");
		CHECK(view.rows[8].id == "restart" && view.rows[8].destructive);
		CHECK(view.rows[9].id == "return" && view.rows[9].destructive);
		CHECK(view.subtitle == "Pausing");
		const uint64_t rev_before = view.revision;
		vm = PausedVm();
		Tick(menu, vm, Input());
		view = menu.BuildView();
		CHECK(view.subtitle == "Paused");
		CHECK(view.revision > rev_before);
	}

	// Navigation clamps at both ends across all 10 rows.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::up);
		CHECK(menu.FocusIndexForTest() == 0);
		Press(menu, vm, &Input::down);
		CHECK(menu.FocusIndexForTest() == 1);
		for (int i = 0; i < 12; i++)
			Press(menu, vm, &Input::down);
		CHECK(menu.FocusIndexForTest() == 9);
	}

	// Slot picker on save and load: Left/Right wrap across slots 1..10 and share state.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		std::vector<PauseSlotInfo> slots;
		for (int sl = 1; sl <= PauseMenu::kMaxSlots; sl++)
			slots.push_back({sl, sl == 3, false, false, sl == 3 ? "Saved" : "", ""});
		slots.push_back({-1, false, false, false, "", ""});
		menu.SetSlots(slots); // only slot 3 is occupied
		VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::down); // save row
		CHECK(menu.SelectedSlot() == 1);
		CHECK(menu.BuildView().picker_hint == "< > Slot");
		CHECK(menu.BuildView().rows[1].value == "< Slot 1 >");
		CHECK(menu.BuildView().rows[1].detail == "Empty");
		// Wrap backwards 1 -> 10
		Press(menu, vm, &Input::left);
		CHECK(menu.SelectedSlot() == 10);
		// Wrap forwards 10 -> 1, then step to slot 4 with Right
		Press(menu, vm, &Input::right);
		CHECK(menu.SelectedSlot() == 1);
		Press(menu, vm, &Input::right);
		Press(menu, vm, &Input::right);
		Press(menu, vm, &Input::right);
		CHECK(menu.SelectedSlot() == 4);
		// Save posts slot 4 and stays open; completion event becomes a toast.
		Press(menu, vm, &Input::cross);
		CHECK(sink.LastIs(CommandType::SaveState));
		CHECK(sink.posted.back().number == 4);
		CHECK(menu.IsOpen());
		Tick(menu, vm, Input(), 0.016, {Event(CommandType::SaveState, CommandStatus::Succeeded, "Saved slot 4")});
		CHECK(menu.BuildView().toast == "Saved slot 4");

		// Move to Load row: still on slot 4 (empty until status updates), so Cross is ignored.
		Press(menu, vm, &Input::down);
		CHECK(menu.BuildView().rows[2].disabled);
		const size_t before_load = sink.posted.size();
		Press(menu, vm, &Input::cross);
		CHECK(sink.posted.size() == before_load);

		// Step left to slot 3 (occupied): Load row enables and posts slot 3.
		Press(menu, vm, &Input::left);
		CHECK(menu.SelectedSlot() == 3);
		CHECK(!menu.BuildView().rows[2].disabled);
		CHECK(menu.BuildView().rows[2].value == "< Slot 3 >");
		CHECK(menu.BuildView().rows[2].detail == "Saved");
		Press(menu, vm, &Input::cross);
		CHECK(sink.LastIs(CommandType::LoadState));
		CHECK(sink.posted.back().number == 3);
		// Failure keeps overlay open with toast.
		Tick(menu, vm, Input(), 0.016, {Event(CommandType::LoadState, CommandStatus::Failed, "Load slot 3 failed")});
		CHECK(menu.IsOpen());
		CHECK(menu.BuildView().toast == "Load slot 3 failed");
		// Success closes overlay and resumes.
		Tick(menu, vm, Input(), 0.016, {Event(CommandType::LoadState, CommandStatus::Succeeded, "Loaded slot 3")});
		CHECK(!menu.IsOpen());
		CHECK(menu.LastCloseReason() == "load state");
		CHECK(sink.LastIs(CommandType::ResumeVm));

		// Re-opening preserves selected slot (3); Reset() returns it to slot 1.
		menu.Open(vm.title);
		CHECK(menu.SelectedSlot() == 3);
		menu.Reset();
		CHECK(!menu.IsOpen());
		CHECK(menu.SelectedSlot() == 1);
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

	// Without scanned slot metadata or vm occupancy bits, slot 1 is not optimistically treated as occupied.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		VmStatus vm = PausedVm();
		vm.occupied_slots = 0;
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
		CHECK(menu.LastCloseReason() == "load state");
		CHECK(sink.LastIs(CommandType::ResumeVm));
	}

	// Disc swap: single-disc disabled, two-disc posts the other disc, three-disc allows picking disc 2 or 3.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		VmStatus vm = PausedVm();
		vm.disc_index = 1;
		vm.disc_count = 1;
		CHECK(Opened(menu, sink, vm));
		for (int i = 0; i < 4; i++)
			Press(menu, vm, &Input::down); // disc row
		CHECK(menu.BuildView().rows[4].disabled);
		CHECK(menu.BuildView().rows[4].detail == "Single-disc game");
		const size_t before = sink.posted.size();
		Press(menu, vm, &Input::cross);
		CHECK(sink.posted.size() == before);

		// Two discs, currently on disc 1: the swap target is disc 2 automatically.
		vm.disc_count = 2;
		vm.disc_index = 1;
		Tick(menu, vm, Input());
		CHECK(!menu.BuildView().rows[4].disabled);
		CHECK(menu.TargetDisc() == 2);
		Press(menu, vm, &Input::cross);
		CHECK(sink.LastIs(CommandType::ChangeDisc));
		CHECK(sink.posted.back().number == 2);

		// Multi-disc (3 discs, currently on disc 1): defaults to target 2; Right picks 3; Right skips current 1 -> 2.
		vm.disc_count = 3;
		vm.disc_index = 1;
		Tick(menu, vm, Input());
		CHECK(!menu.BuildView().rows[4].disabled);
		CHECK(menu.TargetDisc() == 2);
		CHECK(menu.BuildView().picker_hint == "< > Disc");
		Press(menu, vm, &Input::right);
		CHECK(menu.TargetDisc() == 3);
		Press(menu, vm, &Input::right);
		CHECK(menu.TargetDisc() == 2);
		Press(menu, vm, &Input::left);
		CHECK(menu.TargetDisc() == 3);
		Press(menu, vm, &Input::cross);
		CHECK(sink.LastIs(CommandType::ChangeDisc));
		CHECK(sink.posted.back().number == 3);
		Tick(menu, vm, Input(), 0.016, {Event(CommandType::ChangeDisc, CommandStatus::Succeeded, "Switched to Disc 3 of 3")});
		CHECK(menu.IsOpen());
		CHECK(menu.BuildView().toast == "Switched to Disc 3 of 3");
	}

	// Resume posts ResumeVm and closes; circle and pause combo close with resume as well.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::cross);
		CHECK(!menu.IsOpen());
		CHECK(menu.LastCloseReason() == "resume");
		CHECK(sink.LastIs(CommandType::ResumeVm));
	}
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::circle);
		CHECK(!menu.IsOpen());
		CHECK(menu.LastCloseReason() == "circle");
		CHECK(sink.LastIs(CommandType::ResumeVm));
	}
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		Press(menu, vm, &Input::options);
		CHECK(!menu.IsOpen());
		CHECK(menu.LastCloseReason() == "combo");
		CHECK(sink.LastIs(CommandType::ResumeVm));
	}

	// Closing before PauseVm lands still posts ResumeVm so a queued PauseVm cannot leave the VM stuck paused.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = RunningVm();
		CHECK(Opened(menu, sink, vm));
		CHECK(sink.posted.size() == 1 && sink.posted[0].type == CommandType::PauseVm);
		Press(menu, vm, &Input::circle);
		CHECK(!menu.IsOpen());
		CHECK(sink.posted.size() == 2 && sink.posted[1].type == CommandType::ResumeVm);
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
	// Vulkan exposes the hardware rows but its resolution choices stop at the 3x product ceiling.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		for (int i = 0; i < 5; i++)
			Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::cross);
		CHECK(menu.InQuickSettingsForTest());
		CHECK(menu.BuildView().rows.size() == 7);
		Press(menu, vm, &Input::right);
		CHECK(sink.LastIs(CommandType::SetSetting));
		CHECK(sink.posted.back().id == "upscale_multiplier");
		CHECK(sink.posted.back().value == "2");
		Press(menu, vm, &Input::right);
		CHECK(sink.posted.back().value == "3");
		Press(menu, vm, &Input::right);
		CHECK(sink.posted.back().value == "1");
		for (const Command& command : sink.posted)
			CHECK(command.type != CommandType::SetSetting || command.id != "upscale_multiplier" || command.value != "4");
		for (int i = 0; i < 6; i++)
			Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::right);
		CHECK(sink.posted.back().id == "@cpu_mode");
		CHECK(sink.posted.back().value == "fast");
		Press(menu, vm, &Input::circle);
		CHECK(!menu.InQuickSettingsForTest());
		CHECK(menu.IsOpen());
	}

	// paraLLEl-GS quick settings use logical resolution values and omit rows whose schema renderer
	// mask marks them Vulkan-only. The platform executor composes the real upscale/pgsSuperSampling pair.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		PauseQuickSettings quick;
		quick.renderer = "parallel-gs";
		quick.upscale = "1";
		menu.SetQuickSettings(quick);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		for (int i = 0; i < 5; i++)
			Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::cross);
		CHECK(menu.InQuickSettingsForTest());
		const PauseMenuView view = menu.BuildView();
		CHECK(view.rows.size() == 5);
		bool saw_fxaa = false, saw_readbacks = false;
		for (const PauseMenuRow& row : view.rows)
		{
			saw_fxaa = saw_fxaa || row.id == "fxaa";
			saw_readbacks = saw_readbacks || row.id == "HWDownloadMode";
		}
		CHECK(!saw_fxaa && !saw_readbacks);
		CHECK(view.rows[0].id == "upscale_multiplier" && view.rows[0].value.find("1x") != std::string::npos);
		Press(menu, vm, &Input::right);
		CHECK(sink.LastIs(CommandType::SetSetting));
		CHECK(sink.posted.back().id == "upscale_multiplier");
		CHECK(sink.posted.back().value == "2");
		Press(menu, vm, &Input::right);
		CHECK(sink.posted.back().value == "3");
		Press(menu, vm, &Input::right);
		CHECK(sink.posted.back().value == "1");
		for (const Command& command : sink.posted)
			CHECK(command.type != CommandType::SetSetting || command.id != "upscale_multiplier" || command.value != "4");
	}

	// Software quick settings show Resolution as fixed native state and never post a resolution write.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		PauseQuickSettings quick;
		quick.renderer = "software";
		quick.upscale = "1";
		menu.SetQuickSettings(quick);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		for (int i = 0; i < 5; i++)
			Press(menu, vm, &Input::down);
		Press(menu, vm, &Input::cross);
		CHECK(menu.InQuickSettingsForTest());
		const PauseMenuView view = menu.BuildView();
		CHECK(view.rows.size() == 5);
		CHECK(view.rows[0].id == "upscale_multiplier" && view.rows[0].disabled && view.rows[0].value.find("1x") != std::string::npos);
		const size_t before = sink.posted.size();
		Press(menu, vm, &Input::right);
		CHECK(sink.posted.size() == before);
	}

	// Auto-tune posts LaunchSmartTune and resumes gameplay immediately.
	{
		FakeSink sink;
		PauseMenu menu(&sink);
		const VmStatus vm = PausedVm();
		CHECK(Opened(menu, sink, vm));
		for (int i = 0; i < 6; i++)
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
		for (int i = 0; i < 7; i++)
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
		for (int i = 0; i < 9; i++)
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
		CHECK(menu.LastCloseReason() == "return to library");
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
		CHECK(menu.LastCloseReason() == "pause timeout");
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
		CHECK(menu.LastCloseReason() == "pause failed");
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
		CHECK(menu.LastCloseReason() == "vm stopped");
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

	// The selected slot survives closing; ResetSession/Reset returns it to slot 1 and drops slot metadata.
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
		VmStatus empty_vm = PausedVm();
		empty_vm.occupied_slots = 0;
		menu.Open(empty_vm.title);
		Tick(menu, empty_vm, Input());
		CHECK(menu.BuildView().rows[2].disabled);
	}

	// A locked slot refuses Quick Save overwrite with a toast instead of a command.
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
