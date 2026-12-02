// Caliza runtime pause menu: deterministic controller-first model for the in-game overlay.
// Supports multi-slot quick save/load (Slots 1-10 + Auto-save), a visual Save States gallery
// with thumbnail previews, Quick Settings, In-Game Auto-Tune, Fast Forward, Restart, multi-disc
// swap and Return. The model owns no VM, save or boot logic: it navigates a small status
// surface and posts contract commands through the narrow backend the platform runtime
// implements. Host tests drive it exactly as the console pad thread does: raw input levels,
// vm status snapshots and command events.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "contract.h"

#include <string>
#include <vector>

namespace caliza
{
// The runtime command sink the pause menu posts to. The platform implementation queues the
// command for the CPU thread that owns the VM; Post never blocks the input thread.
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
	// Renderer-aware logical Resolution value ("1", "2", "3" or "custom"), not necessarily the
	// literal upscale_multiplier bytes. renderer uses settings::RendererKindName values
	// ("vulkan", "parallel-gs" or "software") supplied by the platform adapter.
	std::string upscale = "1";
	std::string renderer = "vulkan";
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
	std::string id; // resume, save, load, slots, disc, quick_settings, smart_tune, fast_forward, restart, return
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
	std::string title;       // the running game's title
	std::string subtitle;    // "Paused", or sub-screen title
	std::string hint;        // footer prompt hint (slot/disc picker, gallery controls)
	std::string picker_hint; // non-empty when Left/Right adjusts a slot or target disc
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

// Deterministic: identical vm/event/input/dt sequences produce identical views and posted
// commands. Input is consumed as levels; edges and direction repeat are generated inside,
// with the same semantics as the shell's UI model.
class PauseMenu
{
public:
	explicit PauseMenu(PauseMenuBackend* backend = nullptr);

	void SetBackend(PauseMenuBackend* backend) { m_backend = backend; }
	void SetQuickSettings(const PauseQuickSettings& settings);
	void SetSlots(const std::vector<PauseSlotInfo>& slots);

	// Opens the overlay and posts PauseVm when the vm is running. Safe to call when already open.
	void Open(const std::string& title);
	// Closes the overlay, posting ResumeVm when the vm is paused (or a PauseVm was already queued).
	// Used by the platform when the session ends externally (vm stopped, shutdown) with resume = false.
	void Close(bool resume, const char* reason = "close");
	// Resets all session-scoped menu state (including selected slot, disc target and quick settings).
	void Reset();
	void ResetSession() { Reset(); }

	void Tick(const VmStatus& vm, const std::vector<CommandEvent>& events, const Input& input, double dt);
	PauseMenuView BuildView() const;

	bool IsOpen() const { return m_open; }
	bool InQuickSettingsForTest() const { return m_page == Page::QuickSettings; }
	bool InSaveStatesForTest() const { return m_page == Page::SaveStates; }
	int ActiveSlotForTest() const { return m_active_slot; }
	int SelectedSlot() const { return m_active_slot; }
	int TargetDisc() const { return m_target_disc; }
	const std::string& LastCloseReason() const { return m_close_reason; }
	int FocusIndexForTest() const;

	// Save-state slot range (1..10); slot 1 is the default, matching the quick-save shortcut.
	static constexpr int kMinSlot = 1;
	static constexpr int kMaxSlot = 10;
	static constexpr int kMaxSlots = kMaxSlot;
	static constexpr int kSlot = kMinSlot;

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
	void SyncTargetDisc();
	void StepDisc(int delta);
	static int MoveClamped(int index, int delta, int count);
	static int SlotForGalleryIndex(int idx);

	PauseMenuBackend* m_backend = nullptr;
	bool m_open = false;
	bool m_wait_release = false; // no edges until every button is up: the opening press is not an action
	Page m_page = Page::Main;
	int m_index = 0;
	int m_quick_index = 0;
	int m_slot_index = 0;
	int m_active_slot = kSlot; // 1..kMaxSlot for Quick Save / Quick Load
	int m_target_disc = 0;
	PauseQuickSettings m_quick;
	std::vector<PauseSlotInfo> m_slots;
	DialogKind m_dialog_kind = DialogKind::None;
	int m_dialog_slot = kSlot;
	int m_dialog_focus = 0; // 0 cancel, 1 confirm
	std::string m_title;
	std::string m_close_reason;
	VmStatus m_vm;
	Input m_previous_input;
	RepeatState m_repeat[4]; // left, right, up, down
	std::string m_toast;
	double m_toast_seconds = 0.0;
	double m_unpaused_seconds = 0.0; // time open while the vm is still running: a pause that never lands closes the overlay
	uint64_t m_revision = 0;
	bool m_return_posted = false;
	bool m_pause_posted = false; // PauseVm is posted on the first tick that sees the vm running
};
} // namespace caliza
