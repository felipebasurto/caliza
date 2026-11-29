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
constexpr int kMainRowCount = 6;
constexpr int kQuickRowCount = 7;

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

struct ChoiceOpt
{
	const char* value;
	const char* label;
};

constexpr ChoiceOpt kUpscaleOpts[] = {{"1", "1x"}, {"2", "2x"}, {"3", "3x"}, {"4", "4x"}};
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
	const bool changed = m_quick.upscale != settings.upscale || m_quick.aspect != settings.aspect ||
		m_quick.deinterlace != settings.deinterlace || m_quick.fxaa != settings.fxaa || m_quick.vsync != settings.vsync ||
		m_quick.readbacks != settings.readbacks || m_quick.cpu_mode != settings.cpu_mode ||
		m_quick.smart_tune_running != settings.smart_tune_running ||
		m_quick.shortcut_label != settings.shortcut_label;
	m_quick = settings;
	if (changed && m_open)
		m_revision++;
}

int PauseMenu::MoveClamped(int index, int delta, int count)
{
	if (count <= 0)
		return 0;
	return std::max(0, std::min(count - 1, index + delta));
}

void PauseMenu::Open(const std::string& title)
{
	if (m_open)
		return;
	m_open = true;
	m_index = 0;
	m_quick_settings_open = false;
	m_quick_index = 0;
	m_dialog_open = false;
	m_dialog_focus = 0;
	m_return_posted = false;
	m_pause_posted = false;
	m_unpaused_seconds = 0.0;
	m_toast.clear();
	m_toast_seconds = 0.0;
	m_title = title;
	m_wait_release = true; // the press that opened the menu is not an action
	m_previous_input = Input();
	for (RepeatState& st : m_repeat)
		st = RepeatState();
	m_revision++;
}

void PauseMenu::Close(bool resume)
{
	if (!m_open)
		return;
	if (resume && m_vm.state == VmState::Paused)
		PostCommand(CommandType::ResumeVm);
	m_open = false;
	m_quick_settings_open = false;
	m_dialog_open = false;
	m_revision++;
}

void PauseMenu::PostCommand(CommandType type, const std::string& id, const std::string& value)
{
	if (!m_backend)
		return;
	Command command;
	command.type = type;
	command.id = id;
	command.value = value;
	if (type == CommandType::SaveState || type == CommandType::LoadState)
		command.number = kSlot;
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

void PauseMenu::ActivateRow()
{
	static const char* const ids[kMainRowCount] = {"resume", "save", "load", "quick_settings", "smart_tune", "return"};
	const std::string id = ids[std::max(0, std::min(kMainRowCount - 1, m_index))];
	if (id == "resume")
	{
		Close(true);
		return;
	}
	if (id == "save")
	{
		if (m_vm.can_save)
			PostCommand(CommandType::SaveState);
		return;
	}
	if (id == "load")
	{
		if (m_vm.can_load)
			PostCommand(CommandType::LoadState);
		return;
	}
	if (id == "quick_settings")
	{
		m_quick_settings_open = true;
		m_quick_index = 0;
		m_revision++;
		return;
	}
	if (id == "smart_tune")
	{
		PostCommand(CommandType::LaunchSmartTune);
		Close(true);
		return;
	}
	// return: destructive, the dialog opens on cancel.
	m_dialog_open = true;
	m_dialog_focus = 0;
	m_revision++;
}

void PauseMenu::ChangeQuickSetting(int direction)
{
	switch (std::max(0, std::min(kQuickRowCount - 1, m_quick_index)))
	{
		case 0:
			m_quick.upscale = CycleOption(kUpscaleOpts, m_quick.upscale, direction);
			PostCommand(CommandType::SetSetting, "upscale_multiplier", m_quick.upscale);
			break;
		case 1:
			m_quick.aspect = CycleOption(kAspectOpts, m_quick.aspect, direction);
			PostCommand(CommandType::SetSetting, "AspectRatio", m_quick.aspect);
			break;
		case 2:
			m_quick.deinterlace = CycleOption(kDeinterlaceOpts, m_quick.deinterlace, direction);
			PostCommand(CommandType::SetSetting, "deinterlace_mode", m_quick.deinterlace);
			break;
		case 3:
			m_quick.fxaa = !m_quick.fxaa;
			PostCommand(CommandType::SetSetting, "fxaa", m_quick.fxaa ? "true" : "false");
			break;
		case 4:
			m_quick.vsync = !m_quick.vsync;
			PostCommand(CommandType::SetSetting, "VsyncEnable", m_quick.vsync ? "true" : "false");
			break;
		case 5:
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
		m_dialog_open = false;
		m_revision++;
		return;
	}
	PostCommand(CommandType::ReturnToLibrary);
	m_return_posted = true;
	// The vm stops and the process re-executes into the library. The overlay closes at once:
	// the state leaving Paused/Running would close it anyway a beat later.
	m_dialog_open = false;
	m_open = false;
	m_revision++;
}

void PauseMenu::Tick(const VmStatus& vm, const std::vector<CommandEvent>& events, const Input& input, double dt)
{
	m_vm = vm;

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
			case CommandType::SetSetting:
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
					Close(true);
				}
				break;
			case CommandType::PauseVm:
				// The vm stays interactive; holding its input captured is the dangerous failure mode.
				if (failed)
					Close(false);
				break;
			case CommandType::ResumeVm:
			case CommandType::LaunchSmartTune:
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
		m_open = false;
		m_quick_settings_open = false;
		m_dialog_open = false;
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
			Close(false);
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
			input.right || input.square || input.triangle || input.l1 || input.r1;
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

	if (m_dialog_open)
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
			m_dialog_open = false;
			m_revision++;
		}
	}
	else if (m_quick_settings_open)
	{
		if (in.up)
		{
			const int moved = MoveClamped(m_quick_index, -1, kQuickRowCount);
			if (moved != m_quick_index)
			{
				m_quick_index = moved;
				m_revision++;
			}
		}
		if (in.down)
		{
			const int moved = MoveClamped(m_quick_index, 1, kQuickRowCount);
			if (moved != m_quick_index)
			{
				m_quick_index = moved;
				m_revision++;
			}
		}
		if (in.left)
			ChangeQuickSetting(-1);
		else if (in.right || in.cross)
			ChangeQuickSetting(1);
		else if (in.circle)
		{
			m_quick_settings_open = false;
			m_revision++;
		}
		else if (in.options)
			Close(true);
	}
	else
	{
		if (in.up)
		{
			const int moved = MoveClamped(m_index, -1, kMainRowCount);
			if (moved != m_index)
			{
				m_index = moved;
				m_revision++;
			}
		}
		if (in.down)
		{
			const int moved = MoveClamped(m_index, 1, kMainRowCount);
			if (moved != m_index)
			{
				m_index = moved;
				m_revision++;
			}
		}
		if (in.circle || in.options)
			Close(true);
		else if (in.cross)
			ActivateRow();
	}

	m_previous_input = input;
}

PauseMenuView PauseMenu::BuildView() const
{
	PauseMenuView view;
	view.open = m_open;
	view.in_quick_settings = m_quick_settings_open;
	view.revision = m_revision;
	if (!m_open)
		return view;

	view.title = m_title;
	if (m_quick_settings_open)
	{
		view.subtitle = "Quick settings (saved for this game)";
		view.hint = "Left/Right or X: change  ·  O: back";
		struct QuickRow
		{
			const char* id;
			const char* label;
			std::string value;
			const char* detail;
		};
		const QuickRow rows[kQuickRowCount] = {
			{"upscale_multiplier", "Resolution", LabelFor(kUpscaleOpts, m_quick.upscale), "Internal rendering sharpness"},
			{"AspectRatio", "Aspect ratio", LabelFor(kAspectOpts, m_quick.aspect), "Screen proportions"},
			{"deinterlace_mode", "Deinterlacing", LabelFor(kDeinterlaceOpts, m_quick.deinterlace), "Removes interlaced lines and shimmer"},
			{"fxaa", "Anti-aliasing (FXAA)", m_quick.fxaa ? "On" : "Off", "Smooths jagged edges"},
			{"VsyncEnable", "VSync", m_quick.vsync ? "On" : "Off", "Prevents screen tearing"},
			{"HWDownloadMode", "GPU readbacks", LabelFor(kReadbackOpts, m_quick.readbacks), "Try Don't wait if game is slow"},
			{"@cpu_mode", "CPU speed mode", LabelFor(kCpuModeOpts, m_quick.cpu_mode), "Underclock EE/skip cycles for heavy PS2 games"},
		};
		for (int i = 0; i < kQuickRowCount; i++)
		{
			PauseMenuRow row;
			row.id = rows[i].id;
			row.label = rows[i].label;
			row.value = rows[i].value;
			row.detail = rows[i].detail;
			row.focused = i == m_quick_index && !m_dialog_open;
			view.rows.push_back(std::move(row));
		}
	}
	else
	{
		view.subtitle = m_vm.state == VmState::Paused ? "Paused" : "Pausing";
		view.hint = "X: select  ·  O / " + m_quick.shortcut_label + ": resume";
		struct RowSpec
		{
			const char* id;
			const char* label;
			const char* value;
			bool disabled;
			const char* detail_disabled;
			const char* detail;
			bool destructive;
		};
		const RowSpec specs[kMainRowCount] = {
			{"resume", "Resume", "", false, "", "Back to the game", false},
			{"save", "Save state", "", !m_vm.can_save, "Unavailable right now", "Slot 1", false},
			{"load", "Load state", "", !m_vm.can_load, "No state is available", "Slot 1", false},
			{"quick_settings", "Quick settings", "", false, "", "Resolution, deinterlace, FXAA, VSync", false},
			{"smart_tune", m_quick.smart_tune_running ? "Cancel auto-tune" : "Auto-tune graphics", "", false, "",
				m_quick.smart_tune_running ? "Stop running auto-tune and restore" : "Test resolution, FXAA & speed while playing", false},
			{"return", "Return to library", "", false, "", "Unsaved progress is lost", true},
		};
		for (int i = 0; i < kMainRowCount; i++)
		{
			PauseMenuRow row;
			row.id = specs[i].id;
			row.label = specs[i].label;
			row.value = specs[i].value;
			row.detail = specs[i].disabled ? specs[i].detail_disabled : specs[i].detail;
			row.focused = i == m_index && !m_dialog_open;
			row.disabled = specs[i].disabled;
			row.destructive = specs[i].destructive;
			view.rows.push_back(std::move(row));
		}
	}

	view.dialog_open = m_dialog_open;
	if (m_dialog_open)
	{
		view.dialog_title = "Return to library?";
		view.dialog_body = "The current game session closes. Unsaved progress in memory is lost.";
		view.cancel_label = "Cancel";
		view.confirm_label = "Return";
		view.dialog_focus = m_dialog_focus;
	}
	view.toast = m_toast;
	return view;
}
} // namespace caliza
