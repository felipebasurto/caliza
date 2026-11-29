// Caliza runtime pause menu: deterministic controller-first model for the in-game overlay.
// Supports multi-slot quick save/load (Slots 1-10 + Auto-save), visual Save States gallery
// with thumbnail previews, Quick Settings, In-Game Auto-Tune, Fast Forward, Restart and Return.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "contract.h"

#include <string>
#include <vector>

namespace caliza
{
class PauseMenuBackend
{
public:
	virtual ~PauseMenuBackend() = default;
	virtual CommandId Post(const Command& command) = 0;
};

struct PauseSlotInfo
{
	int slot = 1; // 1..10, or -1 for Auto-save
	bool occupied = false;
	bool locked = false;
	bool latest = false;
	std::string timestamp;  // e.g. "Nov 29 · 20:41"
	std::string thumb_path; // optional screenshot thumbnail file beside .p2s
};

struct PauseQuickSettings
{
	std::string upscale = "1";
	std::string aspect = "Auto 4:3/3:2";
	std::string deinterlace = "0";
	bool fxaa = false;
	bool vsync = true;
	std::string readbacks = "0";
	std::string cpu_mode = "normal"; // normal, fast, turbo, max
	bool fast_forward = false;
	bool smart_tune_running = false;
	std::string shortcut_label = "L3 + R3";
};

struct PauseMenuRow
{
	std::string id;
	std::string label;
	std::string value;
	std::string detail;
	bool focused = false;
	bool disabled = false;
	bool destructive = false;
};

struct PauseMenuView
{
	bool open = false;
	bool in_quick_settings = false;
	bool in_save_states = false;
	std::string title;    // the running game's title
	std::string subtitle; // "Paused", or sub-screen title
	std::string hint;     // footer prompt hint
	std::vector<PauseMenuRow> rows;
	// Preview card data when in_save_states is true.
	int preview_slot = 1;
	bool preview_occupied = false;
	bool preview_locked = false;
	bool preview_latest = false;
	std::string preview_title;
	std::string preview_timestamp;
	std::string preview_thumb_path;
	bool dialog_open = false;
	std::string dialog_title;
	std::string dialog_body;
	std::string cancel_label;
	std::string confirm_label;
	int dialog_focus = 0; // 0 cancel, 1 confirm; destructive dialogs always start on cancel
	std::string toast;
	uint64_t revision = 0; // bumped on every visible change, for the renderer's recomposition
};

class PauseMenu
{
public:
	explicit PauseMenu(PauseMenuBackend* backend = nullptr);

	void SetBackend(PauseMenuBackend* backend) { m_backend = backend; }
	void SetQuickSettings(const PauseQuickSettings& settings);
	void SetSlots(const std::vector<PauseSlotInfo>& slots);

	void Open(const std::string& title);
	void Close(bool resume);
	void ResetSession();

	void Tick(const VmStatus& vm, const std::vector<CommandEvent>& events, const Input& input, double dt);
	PauseMenuView BuildView() const;

	bool IsOpen() const { return m_open; }
	bool InQuickSettingsForTest() const { return m_page == Page::QuickSettings; }
	bool InSaveStatesForTest() const { return m_page == Page::SaveStates; }
	int ActiveSlotForTest() const { return m_active_slot; }
	int FocusIndexForTest() const;

	static constexpr int kSlot = 1;
	static constexpr int kMaxSlots = 10;

private:
	enum class Page
	{
		Main,
		SaveStates,
		QuickSettings,
	};

	enum class DialogKind
	{
		None,
		ReturnToLibrary,
		RestartGame,
		DeleteSlot,
	};

	struct RepeatState
	{
		bool held = false;
		double held_seconds = 0.0;
		double since_last = 0.0;
	};

	struct LogicalInput
	{
		bool up = false, down = false, left = false, right = false;
		bool cross = false, circle = false, square = false, triangle = false, l1 = false, r1 = false, options = false;
	};

	LogicalInput EvaluateInput(const Input& input, double dt);
	void ActivateMainRow();
	void ChangeQuickSetting(int direction);
	void ExecuteDialog();
	void PostCommand(CommandType type, const std::string& id = {}, const std::string& value = {}, int number = 0);
	void SetToast(std::string text);
	const PauseSlotInfo* FindSlot(int slot) const;
	bool SlotOccupied(int slot) const;
	bool SlotLocked(int slot) const;
	std::string SlotSummary(int slot) const;
	static int MoveClamped(int index, int delta, int count);
	static int SlotForGalleryIndex(int idx);

	PauseMenuBackend* m_backend = nullptr;
	bool m_open = false;
	bool m_wait_release = false;
	Page m_page = Page::Main;
	int m_index = 0;
	int m_quick_index = 0;
	int m_slot_index = 0;
	int m_active_slot = 1; // 1..kMaxSlots for Quick Save / Quick Load
	PauseQuickSettings m_quick;
	std::vector<PauseSlotInfo> m_slots;
	DialogKind m_dialog_kind = DialogKind::None;
	int m_dialog_slot = 1;
	int m_dialog_focus = 0; // 0 cancel, 1 confirm
	std::string m_title;
	VmStatus m_vm;
	Input m_previous_input;
	RepeatState m_repeat[4];
	std::string m_toast;
	double m_toast_seconds = 0.0;
	double m_unpaused_seconds = 0.0;
	uint64_t m_revision = 0;
	bool m_return_posted = false;
	bool m_pause_posted = false;
};
} // namespace caliza
