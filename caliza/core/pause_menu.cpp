// Caliza runtime pause menu model (see pause_menu.h).
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pause_menu.h"

#include <algorithm>

namespace caliza
{
namespace
{
constexpr double kRepeatDelay = 0.42;
constexpr double kRepeatInterval = 0.085;
// A pause command that never lands (the vm keeps running) must not hold the game's input
// captured forever: the overlay closes and the game keeps control.
constexpr double kPauseTimeoutSeconds = 2.5;
constexpr double kToastSeconds = 4.0;
constexpr int kMainRowCount = 10;
constexpr int kQuickRowCount = 7;
constexpr int kGalleryRowCount = PauseMenu::kMaxSlot + 1; // Slots 1..10 + Auto-save (-1)

constexpr const char* kMainRowIds[kMainRowCount] = {
	"resume", "save", "load", "slots", "disc", "quick_settings", "smart_tune", "fast_forward", "restart", "return",
};

bool DirectionButton(const Input& in, int index)
{
	switch (index)
	{
		case 0: return in.left;
		case 1: return in.right;
		case 2: return in.up;
		case 3: return in.down;
	}
	return false;
}

bool VisibleVmChanged(const VmStatus& a, const VmStatus& b)
{
	return a.state != b.state || a.can_save != b.can_save || a.can_load != b.can_load ||
	       a.occupied_slots != b.occupied_slots || a.disc_index != b.disc_index || a.disc_count != b.disc_count;
}

struct ChoiceOpt
{
	const char* value;
	const char* label;
};

constexpr ChoiceOpt kUpscaleOpts[] = {{"1", "1x"}, {"2", "2x"}, {"3", "3x"}};
constexpr ChoiceOpt kAspectOpts[] = {{"Auto 4:3/3:2", "Auto"}, {"4:3", "4:3"}, {"16:9", "16:9"}, {"Stretch", "Stretch"}};
constexpr ChoiceOpt kDeinterlaceOpts[] = {{"0", "Auto"}, {"8", "Adaptive"}, {"4", "Bob"}, {"6", "Blend"}, {"1", "Off"}};
constexpr ChoiceOpt kReadbackOpts[] = {{"0", "Accurate"}, {"1", "Whole area"}, {"3", "Don't wait"}, {"4", "Skip"}};
constexpr ChoiceOpt kCpuModeOpts[] = {
	{"normal", "Normal"},
	{"fast", "Fast (75%)"},
	{"turbo", "Turbo (75%+Skip)"},
	{"max", "Max (60%+Skip)"},
};

template <size_t N>
std::string LabelFor(const ChoiceOpt (&opts)[N], const std::string& value)
{
	for (size_t i = 0; i < N; i++)
		if (value == opts[i].value)
			return opts[i].label;
	return value.empty() ? opts[0].label : value;
}

template <size_t N>
std::string CycleOption(const ChoiceOpt (&opts)[N], const std::string& current, int direction)
{
	int idx = 0;
	for (size_t i = 0; i < N; i++)
		if (current == opts[i].value)
		{
			idx = static_cast<int>(i);
			break;
		}
	idx = (idx + direction + static_cast<int>(N)) % static_cast<int>(N);
	return opts[static_cast<size_t>(idx)].value;
}
} // namespace

PauseMenu::PauseMenu(PauseMenuBackend* backend) : m_backend(backend) {}

void PauseMenu::SetQuickSettings(const PauseQuickSettings& settings)
{
	const bool changed = m_quick.renderer != settings.renderer || m_quick.upscale != settings.upscale ||
		m_quick.pgs_super_sampling != settings.pgs_super_sampling || m_quick.aspect != settings.aspect ||
		m_quick.deinterlace != settings.deinterlace || m_quick.fxaa != settings.fxaa || m_quick.vsync != settings.vsync ||
		m_quick.readbacks != settings.readbacks || m_quick.cpu_mode != settings.cpu_mode ||
		m_quick.fast_forward != settings.fast_forward || m_quick.smart_tune_running != settings.smart_tune_running ||
		m_quick.shortcut_label != settings.shortcut_label;
	m_quick = settings;
	if (changed && m_open)
		m_revision++;
}

void PauseMenu::SetSlots(const std::vector<PauseSlotInfo>& slots)
{
	bool changed = slots.size() != m_slots.size();
	if (!changed)
	{
		for (size_t i = 0; i < slots.size(); i++)
		{
			if (slots[i].slot != m_slots[i].slot || slots[i].occupied != m_slots[i].occupied ||
				slots[i].locked != m_slots[i].locked || slots[i].latest != m_slots[i].latest ||
				slots[i].timestamp != m_slots[i].timestamp || slots[i].thumb_path != m_slots[i].thumb_path)
			{
				changed = true;
				break;
			}
		}
	}
	m_slots = slots;
	if (changed && m_open)
		m_revision++;
}

int PauseMenu::FocusIndexForTest() const
{
	if (m_page == Page::QuickSettings)
		return m_quick_index;
	if (m_page == Page::SaveStates)
		return m_slot_index;
	return m_index;
}

int PauseMenu::MoveClamped(int index, int delta, int count)
{
	if (count <= 0)
		return 0;
	return std::max(0, std::min(count - 1, index + delta));
}

int PauseMenu::SlotForGalleryIndex(int idx)
{
	if (idx >= 0 && idx < kMaxSlot)
		return idx + 1;
	return -1; // Auto-save slot
}

const PauseSlotInfo* PauseMenu::FindSlot(int slot) const
{
	for (const PauseSlotInfo& info : m_slots)
		if (info.slot == slot)
			return &info;
	return nullptr;
}

bool PauseMenu::SlotOccupied(int slot) const
{
	if (const PauseSlotInfo* info = FindSlot(slot))
		return info->occupied;
	return false;
}

bool PauseMenu::SlotLocked(int slot) const
{
	if (const PauseSlotInfo* info = FindSlot(slot))
		return info->locked;
	return false;
}

std::string PauseMenu::SlotSummary(int slot) const
{
	if (const PauseSlotInfo* info = FindSlot(slot))
	{
		if (!info->occupied)
			return "Empty";
		return info->timestamp.empty() ? "Saved" : info->timestamp;
	}
	return SlotOccupied(slot) ? "Saved" : "Empty";
}

void PauseMenu::SyncTargetDisc()
{
	if (m_vm.disc_count < 2)
	{
		m_target_disc = 0;
		return;
	}
	const int cur = (m_vm.disc_index >= 1 && m_vm.disc_index <= m_vm.disc_count) ? m_vm.disc_index : 1;
	if (m_target_disc < 1 || m_target_disc > m_vm.disc_count || m_target_disc == cur)
		m_target_disc = (cur % m_vm.disc_count) + 1;
}

void PauseMenu::StepDisc(int delta)
{
	if (m_vm.disc_count <= 2)
		return;
	const int cur = (m_vm.disc_index >= 1 && m_vm.disc_index <= m_vm.disc_count) ? m_vm.disc_index : 1;
	SyncTargetDisc();
	int next = m_target_disc;
	for (int tries = 0; tries < m_vm.disc_count; tries++)
	{
		next += delta;
		if (next < 1)
			next = m_vm.disc_count;
		else if (next > m_vm.disc_count)
			next = 1;
		if (next != cur)
			break;
	}
	if (next != m_target_disc)
	{
		m_target_disc = next;
		m_revision++;
	}
}

void PauseMenu::Open(const std::string& title)
{
	if (m_open)
		return;
	m_open = true;
	m_page = Page::Main;
	m_index = 0;
	m_quick_index = 0;
	m_slot_index = std::max(0, std::min(kMaxSlot - 1, m_active_slot - 1));
	m_active_slot = std::max(kMinSlot, std::min(kMaxSlot, m_active_slot));
	m_dialog_kind = DialogKind::None;
	m_dialog_focus = 0;
	m_return_posted = false;
	m_pause_posted = false;
	m_unpaused_seconds = 0.0;
	m_toast.clear();
	m_toast_seconds = 0.0;
	m_close_reason.clear();
	m_title = title;
	m_wait_release = true; // the press that opened the menu is not an action
	m_previous_input = Input();
	for (RepeatState& st : m_repeat)
		st = RepeatState();
	SyncTargetDisc();
	m_revision++;
}

void PauseMenu::Close(bool resume, const char* reason)
{
	if (!m_open)
		return;
	m_close_reason = reason ? reason : "close";
	if (resume && (m_vm.state == VmState::Paused || m_pause_posted))
		PostCommand(CommandType::ResumeVm);
	m_open = false;
	m_page = Page::Main;
	m_dialog_kind = DialogKind::None;
	m_pause_posted = false;
	m_revision++;
}

void PauseMenu::Reset()
{
	m_open = false;
	m_wait_release = false;
	m_page = Page::Main;
	m_index = 0;
	m_quick_index = 0;
	m_slot_index = 0;
	m_active_slot = kSlot;
	m_target_disc = 0;
	m_quick = PauseQuickSettings();
	m_slots.clear();
	m_dialog_kind = DialogKind::None;
	m_dialog_slot = kSlot;
	m_dialog_focus = 0;
	m_title.clear();
	m_close_reason.clear();
	m_vm = VmStatus();
	m_previous_input = Input();
	for (RepeatState& st : m_repeat)
		st = RepeatState();
	m_toast.clear();
	m_toast_seconds = 0.0;
	m_unpaused_seconds = 0.0;
	m_return_posted = false;
	m_pause_posted = false;
	m_revision++;
}

void PauseMenu::PostCommand(CommandType type, const std::string& id, const std::string& value, int number)
{
	if (!m_backend)
		return;
	Command command;
	command.type = type;
	command.id = id;
	command.value = value;
	command.number = number;
	m_backend->Post(command);
}

void PauseMenu::SetToast(std::string text)
{
	m_toast = std::move(text);
	m_toast_seconds = kToastSeconds;
	m_revision++;
}

PauseMenu::LogicalInput PauseMenu::EvaluateInput(const Input& input, double dt)
{
	LogicalInput out;
	out.cross = input.cross && !m_previous_input.cross;
	out.circle = input.circle && !m_previous_input.circle;
	out.square = input.square && !m_previous_input.square;
	out.triangle = input.triangle && !m_previous_input.triangle;
	out.l1 = input.l1 && !m_previous_input.l1;
	out.r1 = input.r1 && !m_previous_input.r1;
	out.options = input.options && !m_previous_input.options;

	for (int i = 0; i < 4; i++)
	{
		const bool now = DirectionButton(input, i);
		RepeatState& st = m_repeat[i];
		bool emit = false;
		if (now && !st.held)
		{
			emit = true;
			st.held = true;
			st.held_seconds = 0.0;
			st.since_last = 0.0;
		}
		else if (now)
		{
			st.held_seconds += dt;
			st.since_last += dt;
			if (st.held_seconds >= kRepeatDelay && st.since_last >= kRepeatInterval)
			{
				emit = true;
				st.since_last = 0.0;
			}
		}
		else
		{
			st = RepeatState();
		}
		switch (i)
		{
			case 0: out.left = emit; break;
			case 1: out.right = emit; break;
			case 2: out.up = emit; break;
			case 3: out.down = emit; break;
		}
	}
	return out;
}

void PauseMenu::ActivateMainRow()
{
	const std::string id = kMainRowIds[std::max(0, std::min(kMainRowCount - 1, m_index))];
	if (id == "resume")
	{
		Close(true, "resume");
		return;
	}
	if (id == "save")
	{
		if (SlotLocked(m_active_slot))
		{
			SetToast("Slot " + std::to_string(m_active_slot) + " is locked — unlock in Save states");
			return;
		}
		if (m_vm.can_save)
			PostCommand(CommandType::SaveState, "", "", m_active_slot);
		return;
	}
	if (id == "load")
	{
		if (SlotOccupied(m_active_slot))
			PostCommand(CommandType::LoadState, "", "", m_active_slot);
		return;
	}
	if (id == "slots")
	{
		m_page = Page::SaveStates;
		m_slot_index = std::max(0, std::min(kMaxSlot - 1, m_active_slot - 1));
		m_revision++;
		return;
	}
	if (id == "disc")
	{
		if (m_vm.disc_count >= 2)
		{
			SyncTargetDisc();
			PostCommand(CommandType::ChangeDisc, "", "", m_target_disc);
		}
		return;
	}
	if (id == "quick_settings")
	{
		m_page = Page::QuickSettings;
		m_quick_index = 0;
		m_revision++;
		return;
	}
	if (id == "smart_tune")
	{
		PostCommand(CommandType::LaunchSmartTune);
		Close(true, "smart tune");
		return;
	}
	if (id == "fast_forward")
	{
		m_quick.fast_forward = !m_quick.fast_forward;
		PostCommand(CommandType::ToggleFastForward);
		m_revision++;
		return;
	}
	if (id == "restart")
	{
		m_dialog_kind = DialogKind::RestartGame;
		m_dialog_focus = 0;
		m_revision++;
		return;
	}
	// return: destructive, the dialog opens on cancel.
	m_dialog_kind = DialogKind::ReturnToLibrary;
	m_dialog_focus = 0;
	m_revision++;
}

void PauseMenu::ChangeQuickSetting(int direction)
{
	switch (std::max(0, std::min(kQuickRowCount - 1, m_quick_index)))
	{
		case 0:
		{
			if (m_quick.renderer == settings::RendererKind::Software)
				return;
			if (m_quick.renderer == settings::RendererKind::ParallelGS)
			{
				const settings::ResolutionPresentationState state =
					settings::ResolutionPresentation(m_quick.renderer, m_quick.upscale, m_quick.pgs_super_sampling);
				const std::string cur = state.custom ? std::string("1") : state.value;
				const std::string next_logical = CycleOption(kUpscaleOpts, cur, direction);
				settings::ResolutionPgsWrite write;
				if (settings::ResolutionPgsWriteForChoice(next_logical, &write))
				{
					m_quick.upscale = write.upscale_multiplier;
					m_quick.pgs_super_sampling = write.pgs_super_sampling;
					PostCommand(CommandType::SetSetting, "upscale_multiplier", next_logical);
				}
				break;
			}
			m_quick.upscale = CycleOption(kUpscaleOpts, m_quick.upscale, direction);
			PostCommand(CommandType::SetSetting, "upscale_multiplier", m_quick.upscale);
			break;
		}
		case 1:
			m_quick.aspect = CycleOption(kAspectOpts, m_quick.aspect, direction);
			PostCommand(CommandType::SetSetting, "AspectRatio", m_quick.aspect);
			break;
		case 2:
			m_quick.deinterlace = CycleOption(kDeinterlaceOpts, m_quick.deinterlace, direction);
			PostCommand(CommandType::SetSetting, "deinterlace_mode", m_quick.deinterlace);
			break;
		case 3:
			if (m_quick.renderer != settings::RendererKind::VulkanHW)
				return;
			m_quick.fxaa = !m_quick.fxaa;
			PostCommand(CommandType::SetSetting, "fxaa", m_quick.fxaa ? "true" : "false");
			break;
		case 4:
			m_quick.vsync = !m_quick.vsync;
			PostCommand(CommandType::SetSetting, "VsyncEnable", m_quick.vsync ? "true" : "false");
			break;
		case 5:
			if (m_quick.renderer != settings::RendererKind::VulkanHW)
				return;
			m_quick.readbacks = CycleOption(kReadbackOpts, m_quick.readbacks, direction);
			PostCommand(CommandType::SetSetting, "HWDownloadMode", m_quick.readbacks);
			break;
		case 6:
			m_quick.cpu_mode = CycleOption(kCpuModeOpts, m_quick.cpu_mode, direction);
			PostCommand(CommandType::SetSetting, "@cpu_mode", m_quick.cpu_mode);
			break;
	}
	m_revision++;
}

void PauseMenu::ExecuteDialog()
{
	if (m_dialog_focus == 0)
	{
		m_dialog_kind = DialogKind::None;
		m_revision++;
		return;
	}
	const DialogKind kind = m_dialog_kind;
	m_dialog_kind = DialogKind::None;
	if (kind == DialogKind::DeleteSlot)
	{
		PostCommand(CommandType::DeleteSaveState, "", "", m_dialog_slot);
		m_revision++;
		return;
	}
	if (kind == DialogKind::RestartGame)
	{
		PostCommand(CommandType::ResetVm);
		Close(true, "restart");
		return;
	}
	if (kind == DialogKind::ReturnToLibrary)
	{
		PostCommand(CommandType::ReturnToLibrary);
		m_return_posted = true;
		m_close_reason = "return to library";
		// The vm stops and the process re-executes into the library. The overlay closes at once:
		// the state leaving Paused/Running would close it anyway a beat later.
		m_open = false;
		m_pause_posted = false;
		m_revision++;
	}
}

void PauseMenu::Tick(const VmStatus& vm, const std::vector<CommandEvent>& events, const Input& input, double dt)
{
	const bool vm_changed = m_open && VisibleVmChanged(m_vm, vm);
	m_vm = vm;
	SyncTargetDisc();
	if (vm_changed)
		m_revision++;

	if (m_toast_seconds > 0.0)
	{
		m_toast_seconds = std::max(0.0, m_toast_seconds - dt);
		if (m_toast_seconds == 0.0)
		{
			m_toast.clear();
			m_revision++;
		}
	}

	for (const CommandEvent& event : events)
	{
		if (event.status != CommandStatus::Succeeded && event.status != CommandStatus::Failed &&
			event.status != CommandStatus::Cancelled)
			continue;
		const bool failed = event.status != CommandStatus::Succeeded;
		std::string message = event.message;
		if (message.empty())
			message = failed ? "Command failed" : "Done";
		switch (event.type)
		{
			case CommandType::SaveState:
			case CommandType::DeleteSaveState:
			case CommandType::ToggleSlotLock:
			case CommandType::SetSetting:
			case CommandType::ToggleFastForward:
			case CommandType::ChangeDisc:
				SetToast(message);
				break;
			case CommandType::LoadState:
				if (failed)
				{
					SetToast(message);
				}
				else
				{
					// A state was loaded: play continues from it. A failure keeps the overlay open.
					Close(true, "load state");
				}
				break;
			case CommandType::PauseVm:
				// The vm stays interactive; holding its input captured is the dangerous failure mode.
				if (failed)
					Close(false, "pause failed");
				break;
			case CommandType::ResumeVm:
			case CommandType::LaunchSmartTune:
			case CommandType::ResetVm:
				break;
			default:
				SetToast(message);
				break;
		}
	}

	if (!m_open)
	{
		m_previous_input = input;
		return;
	}

	// The vm left the session behind (stopped, failed, shut down): nothing to resume.
	if (!m_return_posted &&
		(vm.state == VmState::Idle || vm.state == VmState::Unavailable || vm.state == VmState::Failed ||
			vm.state == VmState::Stopping))
	{
		m_close_reason = "vm stopped";
		m_open = false;
		m_page = Page::Main;
		m_dialog_kind = DialogKind::None;
		m_pause_posted = false;
		m_revision++;
		m_previous_input = input;
		return;
	}

	// PauseVm is posted here, not in Open(): the model learns the vm state with the first
	// tick, and Open() may run before any status has arrived.
	if (!m_pause_posted && !m_return_posted && vm.state == VmState::Running)
	{
		m_pause_posted = true;
		PostCommand(CommandType::PauseVm);
	}

	// A pause that never lands: close rather than capture input forever.
	if (!m_return_posted && vm.state == VmState::Running)
	{
		m_unpaused_seconds += dt;
		if (m_unpaused_seconds >= kPauseTimeoutSeconds)
		{
			Close(false, "pause timeout");
			m_previous_input = input;
			return;
		}
	}
	else
	{
		m_unpaused_seconds = 0.0;
	}

	if (m_wait_release)
	{
		const bool any = input.cross || input.circle || input.options || input.up || input.down || input.left ||
			input.right || input.square || input.triangle || input.l1 || input.r1 || input.l2 || input.r2;
		m_previous_input = input;
		if (any)
		{
			for (RepeatState& st : m_repeat)
				st = RepeatState();
			return;
		}
		m_wait_release = false;
	}

	const LogicalInput in = EvaluateInput(input, dt);

	if (m_dialog_kind != DialogKind::None)
	{
		if (in.left || in.right || in.up || in.down)
		{
			m_dialog_focus = 1 - m_dialog_focus;
			m_revision++;
		}
		if (in.cross)
			ExecuteDialog();
		else if (in.circle || in.options)
		{
			m_dialog_kind = DialogKind::None;
			m_revision++;
		}
	}
	else if (m_page == Page::QuickSettings)
	{
		if (in.up)
		{
			const int moved = MoveClamped(m_quick_index, -1, kQuickRowCount);
			if (moved != m_quick_index) { m_quick_index = moved; m_revision++; }
		}
		if (in.down)
		{
			const int moved = MoveClamped(m_quick_index, 1, kQuickRowCount);
			if (moved != m_quick_index) { m_quick_index = moved; m_revision++; }
		}
		if (in.left)
			ChangeQuickSetting(-1);
		else if (in.right || in.cross)
			ChangeQuickSetting(1);
		else if (in.circle)
		{
			m_page = Page::Main;
			m_revision++;
		}
		else if (in.options)
			Close(true, "combo");
	}
	else if (m_page == Page::SaveStates)
	{
		if (in.up)
		{
			const int moved = MoveClamped(m_slot_index, -1, kGalleryRowCount);
			if (moved != m_slot_index) { m_slot_index = moved; m_revision++; }
		}
		if (in.down)
		{
			const int moved = MoveClamped(m_slot_index, 1, kGalleryRowCount);
			if (moved != m_slot_index) { m_slot_index = moved; m_revision++; }
		}
		const int slot = SlotForGalleryIndex(m_slot_index);
		if (in.cross)
		{
			if (slot == -1)
			{
				if (SlotOccupied(-1))
					PostCommand(CommandType::LoadState, "", "", -1);
			}
			else if (SlotLocked(slot))
			{
				SetToast("Slot " + std::to_string(slot) + " is locked (L1/R1 to unlock)");
			}
			else if (m_vm.can_save)
			{
				m_active_slot = slot;
				PostCommand(CommandType::SaveState, "", "", slot);
			}
		}
		else if (in.square)
		{
			if (SlotOccupied(slot))
			{
				if (slot > 0)
					m_active_slot = slot;
				PostCommand(CommandType::LoadState, "", "", slot);
			}
		}
		else if (in.l1 || in.r1)
		{
			if (slot > 0 && SlotOccupied(slot))
				PostCommand(CommandType::ToggleSlotLock, "", "", slot);
		}
		else if (in.triangle && SlotOccupied(slot))
		{
			if (SlotLocked(slot))
			{
				SetToast("Slot " + std::to_string(slot) + " is locked (L1/R1 to unlock)");
			}
			else
			{
				m_dialog_kind = DialogKind::DeleteSlot;
				m_dialog_slot = slot;
				m_dialog_focus = 0;
				m_revision++;
			}
		}
		else if (in.circle)
		{
			m_page = Page::Main;
			m_revision++;
		}
		else if (in.options)
			Close(true, "combo");
	}
	else
	{
		if (in.up)
		{
			const int moved = MoveClamped(m_index, -1, kMainRowCount);
			if (moved != m_index) { m_index = moved; m_revision++; }
		}
		if (in.down)
		{
			const int moved = MoveClamped(m_index, 1, kMainRowCount);
			if (moved != m_index) { m_index = moved; m_revision++; }
		}
		const std::string focused_id = kMainRowIds[std::max(0, std::min(kMainRowCount - 1, m_index))];
		if ((in.left || in.right || in.l1 || in.r1) && (focused_id == "save" || focused_id == "load"))
		{
			// Inline slot picker on Quick save / Quick load; shoulders mirror Left/Right.
			const int delta = (in.left || in.l1) ? -1 : 1;
			m_active_slot = ((m_active_slot - 1 + delta + kMaxSlot) % kMaxSlot) + 1;
			m_revision++;
		}
		else if ((in.left || in.right || in.l1 || in.r1) && focused_id == "disc" && m_vm.disc_count > 2)
		{
			StepDisc((in.left || in.l1) ? -1 : 1);
		}
		else if ((in.left || in.right) && focused_id == "fast_forward")
		{
			m_quick.fast_forward = !m_quick.fast_forward;
			PostCommand(CommandType::ToggleFastForward);
			m_revision++;
		}
		else if (in.circle)
			Close(true, "circle");
		else if (in.options)
			Close(true, "combo");
		else if (in.cross)
			ActivateMainRow();
	}

	m_previous_input = input;
}

PauseMenuView PauseMenu::BuildView() const
{
	PauseMenuView view;
	view.open = m_open;
	view.in_quick_settings = m_page == Page::QuickSettings;
	view.in_save_states = m_page == Page::SaveStates;
	view.revision = m_revision;
	if (!m_open)
		return view;

	view.title = m_title;
	if (m_page == Page::QuickSettings)
	{
		view.subtitle = "Quick settings (saved for this game)";
		view.hint = "Left/Right or X: change  ·  O: back";
		const bool is_hw = m_quick.renderer == settings::RendererKind::VulkanHW;
		const settings::ResolutionPresentationState res_state =
			settings::ResolutionPresentation(m_quick.renderer, m_quick.upscale, m_quick.pgs_super_sampling);
		std::string res_label = "Custom";
		if (!res_state.custom)
		{
			for (const settings::Choice& ch : res_state.choices)
			{
				if (ch.value == res_state.value)
				{
					res_label = ch.label;
					break;
				}
			}
		}
		else if (m_quick.renderer == settings::RendererKind::ParallelGS)
		{
			res_label = "Custom (PGS " + m_quick.pgs_super_sampling + ")";
		}
		else
		{
			res_label = m_quick.upscale + "x (custom)";
		}
		struct QuickRow
		{
			const char* id;
			const char* label;
			std::string value;
			std::string detail;
			bool disabled;
		};
		const QuickRow rows[kQuickRowCount] = {
			{"upscale_multiplier", "Resolution", res_label, res_state.description, m_quick.renderer == settings::RendererKind::Software},
			{"AspectRatio", "Aspect ratio", LabelFor(kAspectOpts, m_quick.aspect), "Screen proportions", false},
			{"deinterlace_mode", "Deinterlacing", LabelFor(kDeinterlaceOpts, m_quick.deinterlace), "Removes interlaced lines and shimmer", false},
			{"fxaa", "Anti-aliasing (FXAA)", is_hw ? (m_quick.fxaa ? "On" : "Off") : "N/A",
				is_hw ? "Smooths jagged edges" : "Only applies to the Vulkan HW renderer", !is_hw},
			{"VsyncEnable", "VSync", m_quick.vsync ? "On" : "Off", "Prevents screen tearing", false},
			{"HWDownloadMode", "GPU readbacks", is_hw ? LabelFor(kReadbackOpts, m_quick.readbacks) : "N/A",
				is_hw ? "Try Don't wait if game is slow" : "Only applies to the Vulkan HW renderer", !is_hw},
			{"@cpu_mode", "CPU speed mode", LabelFor(kCpuModeOpts, m_quick.cpu_mode), "Underclock EE/skip cycles for heavy PS2 games", false},
		};
		for (int i = 0; i < kQuickRowCount; i++)
		{
			PauseMenuRow row;
			row.id = rows[i].id;
			row.label = rows[i].label;
			row.value = rows[i].value;
			row.detail = rows[i].detail;
			row.disabled = rows[i].disabled;
			row.focused = i == m_quick_index && m_dialog_kind == DialogKind::None;
			view.rows.push_back(std::move(row));
		}
	}
	else if (m_page == Page::SaveStates)
	{
		view.subtitle = "Save states (Slots 1–10 + Auto-save)";
		const int focused_slot = SlotForGalleryIndex(m_slot_index);
		const PauseSlotInfo* focused_info = FindSlot(focused_slot);
		view.preview_slot = focused_slot;
		view.preview_occupied = SlotOccupied(focused_slot);
		view.preview_locked = focused_info && focused_info->locked;
		view.preview_latest = focused_info && focused_info->latest;
		view.preview_title = focused_slot == -1 ? "Auto-save" : ("Slot " + std::to_string(focused_slot));
		if (view.preview_locked)
			view.preview_title += " [Locked]";
		else if (view.preview_latest)
			view.preview_title += " · Latest";
		view.preview_timestamp = SlotSummary(focused_slot);
		if (focused_info)
			view.preview_thumb_path = focused_info->thumb_path;
		view.hint = focused_slot == -1
			? "X / Square: load  ·  Triangle: delete  ·  O: back"
			: "X: save  ·  Square: load  ·  L1/R1: lock  ·  Triangle: delete  ·  O: back";
		for (int i = 0; i < kGalleryRowCount; i++)
		{
			const int slot = SlotForGalleryIndex(i);
			const PauseSlotInfo* info = FindSlot(slot);
			const bool occ = SlotOccupied(slot);
			const bool locked = info && info->locked;
			const bool latest = info && info->latest;
			PauseMenuRow row;
			row.id = slot == -1 ? "slot:auto" : ("slot:" + std::to_string(slot));
			row.label = slot == -1 ? "Auto-save" : ("Slot " + std::to_string(slot));
			if (locked)
				row.value = "Locked";
			else if (latest && occ)
				row.value = "Latest";
			else
				row.value = occ ? "Saved" : "Empty";
			row.detail = occ ? SlotSummary(slot) : (slot == -1 ? "Saved automatically on exit" : "Press X to save here");
			row.focused = i == m_slot_index && m_dialog_kind == DialogKind::None;
			row.disabled = (slot == -1 && !occ);
			view.rows.push_back(std::move(row));
		}
	}
	else
	{
		view.subtitle = m_vm.state == VmState::Paused ? "Paused" : "Pausing";
		view.hint = "X: select  ·  Left/Right: slot  ·  O / " + m_quick.shortcut_label + ": resume";
		const std::string slot_tag = "< Slot " + std::to_string(m_active_slot) + " >";
		const bool active_occ = SlotOccupied(m_active_slot);
		const std::string slot_detail = SlotSummary(m_active_slot);
		int saved_count = 0;
		for (int s = 1; s <= kMaxSlot; s++)
			if (SlotOccupied(s))
				saved_count++;
		const std::string gallery_val = saved_count > 0 ? (std::to_string(saved_count) + " saved") : "Empty";

		const int cur_disc = (m_vm.disc_index >= 1 && m_vm.disc_index <= m_vm.disc_count) ? m_vm.disc_index : 1;
		const int next_disc = (m_target_disc >= 1 && m_target_disc <= m_vm.disc_count && m_target_disc != cur_disc)
			? m_target_disc
			: (m_vm.disc_count >= 2 ? (cur_disc % m_vm.disc_count) + 1 : 0);
		const bool disc_focused = (m_index == 4 && m_dialog_kind == DialogKind::None);
		std::string disc_detail;
		if (m_vm.disc_count < 2)
		{
			disc_detail = "Single-disc game";
		}
		else if (m_vm.disc_count == 2)
		{
			disc_detail = "Disc " + std::to_string(cur_disc) + " of 2 — switch to Disc " + std::to_string(next_disc);
		}
		else
		{
			const std::string body = "Disc " + std::to_string(cur_disc) + " of " + std::to_string(m_vm.disc_count) +
				" — switch to Disc " + std::to_string(next_disc);
			disc_detail = disc_focused ? ("< " + body + " >") : body;
		}

		const bool save_focused = (m_index == 1 && m_dialog_kind == DialogKind::None);
		const bool load_focused = (m_index == 2 && m_dialog_kind == DialogKind::None);
		if (save_focused || load_focused)
			view.picker_hint = "< > Slot";
		else if (disc_focused && m_vm.disc_count > 2)
			view.picker_hint = "< > Disc";

		struct RowSpec
		{
			const char* id;
			const char* label;
			std::string value;
			bool disabled;
			std::string detail;
			bool destructive;
		};
		const RowSpec specs[kMainRowCount] = {
			{"resume", "Resume", "", false, "Back to the game", false},
			{"save", "Quick save", slot_tag, !m_vm.can_save, m_vm.can_save ? slot_detail : "Unavailable right now", false},
			{"load", "Quick load", slot_tag, !active_occ, active_occ ? slot_detail : "Empty slot (Left/Right to switch)", false},
			{"slots", "Save states", gallery_val, false, "Browse slots 1–10 & Auto-save with previews", false},
			{"disc", "Change disc", "", m_vm.disc_count < 2, disc_detail, false},
			{"quick_settings", "Quick settings", "", false, "Resolution, deinterlace, FXAA, VSync, CPU", false},
			{"smart_tune", m_quick.smart_tune_running ? "Cancel auto-tune" : "Auto-tune graphics", "", false,
				m_quick.smart_tune_running ? "Stop running auto-tune and restore" : "Find best resolution, FXAA & speed now", false},
			{"fast_forward", "Fast forward", m_quick.fast_forward ? "On" : "Off", false, "Speed up intros or slow sections", false},
			{"restart", "Restart game", "", false, "Reboot this PS2 disc from the start", true},
			{"return", "Return to library", "", false, "Auto-saves resume slot and exits to library", true},
		};
		for (int i = 0; i < kMainRowCount; i++)
		{
			PauseMenuRow row;
			row.id = specs[i].id;
			row.label = specs[i].label;
			row.value = specs[i].value;
			row.detail = specs[i].detail;
			row.focused = i == m_index && m_dialog_kind == DialogKind::None;
			row.disabled = specs[i].disabled;
			row.destructive = specs[i].destructive;
			view.rows.push_back(std::move(row));
		}
	}

	view.dialog_open = m_dialog_kind != DialogKind::None;
	if (m_dialog_kind == DialogKind::ReturnToLibrary)
	{
		view.dialog_title = "Return to library?";
		view.dialog_body = "Caliza saves an auto-resume snapshot and returns to the library.";
		view.cancel_label = "Cancel";
		view.confirm_label = "Return";
		view.dialog_focus = m_dialog_focus;
	}
	else if (m_dialog_kind == DialogKind::RestartGame)
	{
		view.dialog_title = "Restart game?";
		view.dialog_body = "The running game reboots from the start. Unsaved progress is lost.";
		view.cancel_label = "Cancel";
		view.confirm_label = "Restart";
		view.dialog_focus = m_dialog_focus;
	}
	else if (m_dialog_kind == DialogKind::DeleteSlot)
	{
		view.dialog_title = m_dialog_slot == -1 ? "Delete Auto-save?" : ("Delete Slot " + std::to_string(m_dialog_slot) + "?");
		view.dialog_body = "This saved state and its screenshot preview will be removed.";
		view.cancel_label = "Cancel";
		view.confirm_label = "Delete";
		view.dialog_focus = m_dialog_focus;
	}
	view.toast = m_toast;
	return view;
}
} // namespace caliza
