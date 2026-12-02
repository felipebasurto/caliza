// Caliza in-game pause menu: platform glue (see OrbisPauseMenu.h). The menu's behaviour is the
// host-tested model in caliza/core/pause_menu.cpp; this file is the thread plumbing plus the
// panel's CPU rasterisation, in the Estratos palette, with the same Roboto/PromptFont data the
// frontend embeds. Needs proper testing on the console: trigger detection, save/load while
// paused, disc swap while paused, and the blend pipeline over the paused re-presents.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "OrbisPauseMenu.h"

#include "caliza/core/pause_menu.h"
#include "caliza/core/settings_schema.h"
#include "ps5/frontend/fe_settings.h"

#include "Config.h"
#include "MTGS.h"
#include "VMManager.h"
#include "common/Error.h"
#include "common/FileSystem.h"

#ifdef ORBIS_VULKAN
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSTexture.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <vector>

// main-boot.cpp & ProsperoSmartTune.cpp: the existing back-to-menu, disc-set and settings flows
// (all called on the CPU thread).
void OrbisBackToMenuCpu();
void OrbisDiscStatus(int* out_index, int* out_count, std::string* out_label);
bool OrbisChangeDiscIndexCpu(int target_index_1based, std::string* out_label, std::string* out_error);
void orbis_reload_gs_ini_cpu();
const char* OrbisGameIniPath();
void OrbisOSDLabel(const char* text);
void OrbisOSDLabelDuration(const char* text, int frames);
bool OrbisSmartTuneIsRunning();
void OrbisSmartTuneStartFromMenu();
void OrbisSmartTuneCancel();
bool OrbisSmartTuneCancelAndWait(int timeout_ms);

namespace
{
// -------------------------------------------------------------------------------------------------
// Shared state. s_vm is written by the CPU thread and read by the pad thread; s_view is written by
// the pad thread and read by the GS thread. Both are small and mutex-protected; the readers copy.
// -------------------------------------------------------------------------------------------------
std::mutex s_state_mtx;
caliza::VmStatus s_vm;
caliza::PauseMenuView s_view;
caliza::PauseQuickSettings s_quick_settings;
std::vector<caliza::PauseSlotInfo> s_slots;
std::string s_trigger_label = "L3 + R3"; // published by the pad thread for the startup hint
std::atomic<bool> s_view_visible{false};
std::atomic<uint64_t> s_view_revision{0};
std::atomic<bool> s_slots_dirty{true};
std::atomic<bool> s_hint_shown{false};

struct QueuedCommand
{
	caliza::Command command;
	caliza::CommandId id = 0;
};
std::mutex s_cmd_mtx;
std::deque<QueuedCommand> s_commands;
std::mutex s_evt_mtx;
std::deque<caliza::CommandEvent> s_events;
std::atomic<caliza::CommandId> s_next_id{1};
std::atomic<bool> s_reset_requested{false};

class RuntimeSink : public caliza::PauseMenuBackend
{
public:
	caliza::CommandId Post(const caliza::Command& command) override
	{
		const caliza::CommandId id = s_next_id.fetch_add(1, std::memory_order_relaxed);
		{
			std::lock_guard<std::mutex> lock(s_cmd_mtx);
			s_commands.push_back({command, id});
		}
		return id;
	}
};

RuntimeSink s_sink;
caliza::PauseMenu s_menu(&s_sink);

// Pad-thread-owned trigger and capture state.
orbis_padmap::PauseTriggerWatch s_pause_watch;
bool s_open_release_wait = false;
bool s_close_capture = false;
std::string s_opened_combo;

double ElapsedMs(std::chrono::steady_clock::time_point start)
{
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void PushEvent(caliza::CommandId id, caliza::CommandType type, caliza::CommandStatus status, std::string message)
{
	caliza::CommandEvent event;
	event.command = id;
	event.type = type;
	event.status = status;
	event.message = std::move(message);
	std::lock_guard<std::mutex> lock(s_evt_mtx);
	s_events.push_back(std::move(event));
}

caliza::VmState MapVmState(VMState state)
{
	switch (state)
	{
		case VMState::Shutdown: return caliza::VmState::Idle;
		case VMState::Initializing: return caliza::VmState::Starting;
		case VMState::Running: return caliza::VmState::Running;
		case VMState::Paused: return caliza::VmState::Paused;
		case VMState::Resetting: return caliza::VmState::Running;
		case VMState::Stopping: return caliza::VmState::Stopping;
	}
	return caliza::VmState::Unavailable;
}

std::string ThumbPathFor(const std::string& p2s_path)
{
	return p2s_path.empty() ? std::string() : (p2s_path + ".thumb");
}

std::string LockPathFor(const std::string& p2s_path)
{
	return p2s_path.empty() ? std::string() : (p2s_path + ".lock");
}

void FlushPlaytimeSeconds(const std::string& serial, uint64_t add_seconds)
{
	if (serial.empty() || add_seconds == 0)
		return;
	const std::string dir = "/data/caliza/library";
	mkdir(dir.c_str(), 0777);
	const std::string path = dir + "/playtime.txt";
	std::map<std::string, uint64_t> totals;
	if (FILE* f = std::fopen(path.c_str(), "r"))
	{
		char line[128];
		while (std::fgets(line, sizeof(line), f))
		{
			char* eq = std::strchr(line, '=');
			if (!eq)
				continue;
			*eq = 0;
			totals[line] = static_cast<uint64_t>(std::strtoull(eq + 1, nullptr, 10));
		}
		std::fclose(f);
	}
	totals[serial] += add_seconds;
	std::string out;
	for (const auto& kv : totals)
		out += kv.first + "=" + std::to_string(kv.second) + "\n";
	fe::settings::WriteFileAtomic(path, out);
}

static double s_active_play_seconds = 0.0;
static double s_since_autosave_seconds = 0.0;
static double s_unflushed_play_seconds = 0.0;
static auto s_last_pump_time = std::chrono::steady_clock::now();
constexpr double kAutoSaveGraceSeconds = 90.0;
constexpr double kAutoSaveIntervalSeconds = 600.0; // 10 minutes
constexpr double kPlaytimeFlushSeconds = 300.0;    // 5 minutes

std::string FormatSlotTimestamp(const std::string& path)
{
	struct stat st{};
	if (path.empty() || stat(path.c_str(), &st) != 0)
		return {};
	struct tm tm_buf{};
	localtime_r(&st.st_mtime, &tm_buf);
	char buf[32];
	if (std::strftime(buf, sizeof(buf), "%b %d · %H:%M", &tm_buf) == 0)
		return "Saved";
	return buf;
}

void CaptureSlotThumbnail(const std::string& p2s_path)
{
	if (p2s_path.empty() || !MTGS::IsOpen())
		return;
	u32 w = 0, h = 0;
	std::vector<u32> pixels;
	if (!MTGS::SaveMemorySnapshot(320, 180, true, false, &w, &h, &pixels) || w == 0 || h == 0 ||
		w > 1024 || h > 1024 || pixels.size() < static_cast<size_t>(w) * h)
		return;
	for (u32& px : pixels)
		px |= 0xFF000000u;
	const std::string thumb = ThumbPathFor(p2s_path);
	const std::string tmp = thumb + ".tmp";
	FILE* f = std::fopen(tmp.c_str(), "wb");
	if (!f)
		return;
	const uint8_t hdr[8] = {
		'C', 'A', 'L', 'T',
		static_cast<uint8_t>(w & 0xFFu), static_cast<uint8_t>((w >> 8) & 0xFFu),
		static_cast<uint8_t>(h & 0xFFu), static_cast<uint8_t>((h >> 8) & 0xFFu),
	};
	const size_t bytes = static_cast<size_t>(w) * h * 4;
	const bool ok = std::fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr) &&
		std::fwrite(pixels.data(), 1, bytes, f) == bytes && std::fflush(f) == 0;
	std::fclose(f);
	if (!ok)
	{
		std::remove(tmp.c_str());
		return;
	}
	std::rename(tmp.c_str(), thumb.c_str());
}

std::vector<caliza::PauseSlotInfo> ScanSlots(const std::string& serial, u32 crc)
{
	std::vector<caliza::PauseSlotInfo> out;
	if (serial.empty())
		return out;
	out.reserve(caliza::PauseMenu::kMaxSlot + 1);
	time_t newest_mtime = 0;
	int newest_idx = -1;
	auto probe = [&](int slot) {
		caliza::PauseSlotInfo info;
		info.slot = slot;
		const std::string main_path = VMManager::GetSaveStateFileName(serial.c_str(), crc, slot, false);
		const std::string bak_path = VMManager::GetSaveStateFileName(serial.c_str(), crc, slot, true);
		const bool has_main = !main_path.empty() && FileSystem::FileExists(main_path.c_str());
		const bool has_bak = !bak_path.empty() && FileSystem::FileExists(bak_path.c_str());
		info.occupied = has_main || has_bak;
		if (info.occupied)
		{
			const std::string& active_p = has_main ? main_path : bak_path;
			info.timestamp = FormatSlotTimestamp(active_p);
			struct stat st{};
			if (stat(active_p.c_str(), &st) == 0 && st.st_mtime > newest_mtime)
			{
				newest_mtime = st.st_mtime;
				newest_idx = static_cast<int>(out.size());
			}
			const std::string thumb = ThumbPathFor(main_path);
			if (!thumb.empty() && FileSystem::FileExists(thumb.c_str()))
				info.thumb_path = thumb;
			const std::string lock_p = LockPathFor(main_path);
			info.locked = !lock_p.empty() && FileSystem::FileExists(lock_p.c_str());
		}
		out.push_back(std::move(info));
	};
	for (int s = 1; s <= caliza::PauseMenu::kMaxSlot; s++)
		probe(s);
	probe(-1); // Auto-save slot
	if (newest_idx >= 0 && newest_idx < static_cast<int>(out.size()))
		out[static_cast<size_t>(newest_idx)].latest = true;
	return out;
}

std::string FormatAspect(AspectRatioType t)
{
	switch (t)
	{
		case AspectRatioType::R4_3: return "4:3";
		case AspectRatioType::R16_9: return "16:9";
		case AspectRatioType::Stretch: return "Stretch";
		default: return "Auto 4:3/3:2";
	}
}

std::string FormatRuntimeUpscale(float value)
{
	// std::to_string(float) would produce "1.000000", which the integer ini projection rightly treats
	// as custom. Integral live values keep their exact ini spelling; fractional legacy values are passed
	// through as decimal text and therefore project as custom rather than being silently rounded.
	const int integral = static_cast<int>(std::lround(value));
	if (std::fabs(value - static_cast<float>(integral)) < 0.0001f)
		return std::to_string(integral);
	return std::to_string(value);
}

caliza::settings::RendererKind RuntimeRendererKind()
{
	// The running renderer is already boot-resolved; PCSX2's numeric enum uses the same 13/18 values
	// as the ini compatibility path shared with projection and the web backend.
	return caliza::settings::RendererKindForIniValues({}, std::to_string(static_cast<int>(EmuConfig.GS.Renderer)));
}

caliza::PauseQuickSettings ReadCurrentQuickSettings()
{
	caliza::PauseQuickSettings q;
	const caliza::settings::RendererKind renderer = RuntimeRendererKind();
	q.renderer = caliza::settings::RendererKindName(renderer);
	const caliza::settings::ResolutionPresentationState resolution = caliza::settings::ResolutionPresentation(renderer,
		FormatRuntimeUpscale(EmuConfig.GS.UpscaleMultiplier), std::to_string(static_cast<unsigned int>(EmuConfig.GS.PGSSuperSampling)));
	q.upscale = resolution.value;
	q.aspect = FormatAspect(EmuConfig.GS.AspectRatio);
	q.deinterlace = std::to_string(static_cast<int>(EmuConfig.GS.InterlaceMode));
	q.fxaa = EmuConfig.GS.FXAA;
	q.vsync = EmuConfig.GS.VsyncEnable;
	q.readbacks = std::to_string(static_cast<int>(EmuConfig.GS.HWDownloadMode));
	const int rate = static_cast<int>(EmuConfig.Speedhacks.EECycleRate);
	const int skip = static_cast<int>(EmuConfig.Speedhacks.EECycleSkip);
	if (rate <= -2 && skip >= 1)
		q.cpu_mode = "max";
	else if (rate <= -1 && skip >= 1)
		q.cpu_mode = "turbo";
	else if (rate <= -1)
		q.cpu_mode = "fast";
	else
		q.cpu_mode = "normal";
	q.fast_forward = VMManager::GetLimiterMode() == LimiterModeType::Turbo;
	q.smart_tune_running = OrbisSmartTuneIsRunning();
	{
		std::lock_guard<std::mutex> lock(s_state_mtx);
		q.shortcut_label = s_trigger_label;
	}
	return q;
}

void ExecuteCommand(const QueuedCommand& qc)
{
	switch (qc.command.type)
	{
		case caliza::CommandType::PauseVm:
		{
			if (!VMManager::HasValidVM())
			{
				std::printf("[pause] pause error: no active vm\n");
				std::fflush(stdout);
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, "No game is running");
				return;
			}
			if (MTGS::IsOpen())
				MTGS::RunOnGSThread([] { MTGS::SetRunIdle(true); });
			VMManager::SetPaused(true);
			std::printf("[pause] vm paused\n");
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded, "Paused");
			return;
		}
		case caliza::CommandType::ResumeVm:
		{
			if (!VMManager::HasValidVM())
			{
				std::printf("[pause] resume error: no active vm\n");
				std::fflush(stdout);
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, "No game is running");
				return;
			}
			if (MTGS::IsOpen())
				MTGS::RunOnGSThread([] { MTGS::SetRunIdle(false); });
			VMManager::SetPaused(false);
			std::printf("[pause] vm resumed\n");
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded, "Resumed");
			return;
		}
		case caliza::CommandType::SaveState:
		{
			const int slot = qc.command.number != 0 ? qc.command.number : 1;
			const std::string lock_path = LockPathFor(VMManager::GetSaveStateFileName(
				VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC(), slot, false));
			if (!lock_path.empty() && FileSystem::FileExists(lock_path.c_str()))
			{
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed,
					slot == -1 ? "Auto-save is locked" : ("Slot " + std::to_string(slot) + " is locked"));
				return;
			}
			const auto t0 = std::chrono::steady_clock::now();
			bool failed = false;
			std::string error;
			VMManager::SaveStateToSlot(slot, false, [&](const std::string& err) {
				failed = true;
				error = err;
			});
			const double ms = ElapsedMs(t0);
			if (!failed)
			{
				const std::string p2s = VMManager::GetSaveStateFileName(
					VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC(), slot, false);
				CaptureSlotThumbnail(p2s);
				s_slots_dirty.store(true, std::memory_order_release);
				char pill[40];
				std::snprintf(pill, sizeof(pill), "SAVED SLOT %d", slot);
				OrbisOSDLabel(pill);
			}
			std::printf("[pause] save slot %d: %s (%.1f ms)\n", slot, failed ? error.c_str() : "ok", ms);
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, failed ? caliza::CommandStatus::Failed : caliza::CommandStatus::Succeeded,
				failed ? (error.empty() ? "Save failed" : error) : ("Saved to Slot " + std::to_string(slot)));
			return;
		}
		case caliza::CommandType::LoadState:
		{
			const int slot = qc.command.number != 0 ? qc.command.number : 1;
			const auto t0 = std::chrono::steady_clock::now();
			Error err;
			const auto ok_msg = [&]() {
				return slot == -1 ? std::string("Loaded Auto-save") : ("Loaded Slot " + std::to_string(slot));
			};
			if (VMManager::LoadStateFromSlot(slot, false, &err))
			{
				s_active_play_seconds = 0.0;
				s_since_autosave_seconds = 0.0;
				std::printf("[pause] load slot %d: ok (%.1f ms)\n", slot, ElapsedMs(t0));
				std::fflush(stdout);
				OrbisOSDLabel(slot == -1 ? "LOADED AUTO-SAVE" : ("LOADED SLOT " + std::to_string(slot)).c_str());
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded, ok_msg());
				return;
			}
			// A power loss between the writer's two renames can leave only .backup, which is the
			// surviving consistent state (as the hotkey path handles it).
			Error backup_err;
			if (VMManager::LoadStateFromSlot(slot, true, &backup_err))
			{
				s_active_play_seconds = 0.0;
				s_since_autosave_seconds = 0.0;
				std::printf("[pause] slot %d unusable (%s); loaded its backup (%.1f ms)\n", slot,
					err.GetDescription().c_str(), ElapsedMs(t0));
				std::fflush(stdout);
				OrbisOSDLabel(slot == -1 ? "LOADED AUTO-SAVE" : ("LOADED SLOT " + std::to_string(slot)).c_str());
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded, ok_msg());
				return;
			}
			std::printf("[pause] load slot %d: error (%.1f ms): %s (backup: %s)\n", slot, ElapsedMs(t0),
				err.GetDescription().c_str(), backup_err.GetDescription().c_str());
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed,
				"Load slot " + std::to_string(slot) + " failed");
			return;
		}
		case caliza::CommandType::DeleteSaveState:
		{
			const int slot = qc.command.number != 0 ? qc.command.number : 1;
			const std::string serial = VMManager::GetDiscSerial();
			const u32 crc = VMManager::GetDiscCRC();
			const std::string main_p = VMManager::GetSaveStateFileName(serial.c_str(), crc, slot, false);
			const std::string bak_p = VMManager::GetSaveStateFileName(serial.c_str(), crc, slot, true);
			const std::string thumb_p = ThumbPathFor(main_p);
			const std::string lock_p = LockPathFor(main_p);
			if (!lock_p.empty() && FileSystem::FileExists(lock_p.c_str()))
			{
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, "Slot is locked");
				return;
			}
			bool removed = false;
			if (!main_p.empty() && FileSystem::FileExists(main_p.c_str()))
				removed |= FileSystem::DeleteFilePath(main_p.c_str());
			if (!bak_p.empty() && FileSystem::FileExists(bak_p.c_str()))
				removed |= FileSystem::DeleteFilePath(bak_p.c_str());
			if (!thumb_p.empty() && FileSystem::FileExists(thumb_p.c_str()))
				FileSystem::DeleteFilePath(thumb_p.c_str());
			s_slots_dirty.store(true, std::memory_order_release);
			std::printf("[pause] delete slot %d: %s\n", slot, removed ? "deleted" : "not found");
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded,
				slot == -1 ? "Auto-save deleted" : ("Slot " + std::to_string(slot) + " deleted"));
			return;
		}
		case caliza::CommandType::ToggleSlotLock:
		{
			const int slot = qc.command.number != 0 ? qc.command.number : 1;
			const std::string main_p = VMManager::GetSaveStateFileName(
				VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC(), slot, false);
			const std::string lock_p = LockPathFor(main_p);
			if (lock_p.empty())
			{
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, "Slot unavailable");
				return;
			}
			const std::string bak_p = VMManager::GetSaveStateFileName(
				VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC(), slot, true);
			if (!FileSystem::FileExists(main_p.c_str()) && (bak_p.empty() || !FileSystem::FileExists(bak_p.c_str())))
			{
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, "Slot is empty");
				return;
			}
			bool now_locked = false;
			if (FileSystem::FileExists(lock_p.c_str()))
			{
				FileSystem::DeleteFilePath(lock_p.c_str());
				now_locked = false;
			}
			else
			{
				fe::settings::WriteFileAtomic(lock_p, "locked\n");
				now_locked = true;
			}
			s_slots_dirty.store(true, std::memory_order_release);
			std::printf("[pause] slot %d %s\n", slot, now_locked ? "locked" : "unlocked");
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded,
				now_locked ? ("Slot " + std::to_string(slot) + " locked") : ("Slot " + std::to_string(slot) + " unlocked"));
			return;
		}
		case caliza::CommandType::ChangeDisc:
		{
			const int target = qc.command.number;
			const auto t0 = std::chrono::steady_clock::now();
			std::string label, err;
			const bool ok = OrbisChangeDiscIndexCpu(target, &label, &err);
			const double ms = ElapsedMs(t0);
			if (ok)
			{
				std::printf("[pause] disc swap target %d (%s): ok (%.1f ms)\n", target, label.c_str(), ms);
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded,
					label.empty() ? "Disc changed" : ("Switched to " + label));
			}
			else
			{
				std::printf("[pause] disc swap target %d: error (%.1f ms): %s\n", target, ms,
					err.empty() ? "failed" : err.c_str());
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed,
					err.empty() ? "Disc change failed" : err);
			}
			std::fflush(stdout);
			return;
		}
		case caliza::CommandType::ToggleFastForward:
		{
			const bool now_turbo = VMManager::GetLimiterMode() != LimiterModeType::Turbo;
			VMManager::SetLimiterMode(now_turbo ? LimiterModeType::Turbo : LimiterModeType::Nominal);
			OrbisOSDLabel(now_turbo ? "FAST FORWARD ON" : "FAST FORWARD OFF");
			std::printf("[pause] fast forward %s\n", now_turbo ? "on" : "off");
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded,
				now_turbo ? "Fast forward enabled" : "Fast forward disabled");
			return;
		}
		case caliza::CommandType::ResetVm:
		{
			if (!VMManager::HasValidVM())
			{
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, "No game is running");
				return;
			}
			if (MTGS::IsOpen())
				MTGS::RunOnGSThread([] { MTGS::SetRunIdle(false); });
			VMManager::SetPaused(false);
			VMManager::Reset();
			OrbisOSDLabel("GAME RESTARTED");
			std::printf("[pause] game restarted\n");
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded, "Restarted");
			return;
		}
		case caliza::CommandType::SetSetting:
		{
			const char* ini = OrbisGameIniPath();
			const std::string target = (ini && *ini) ? std::string(ini) : std::string("/data/caliza/gs.ini");
			std::string what, error;
			std::vector<fe::settings::Change> changes;
			if (qc.command.id == "@cpu_mode")
			{
				const char* rate = "0";
				const char* skip = "0";
				if (qc.command.value == "fast") { rate = "-1"; skip = "0"; }
				else if (qc.command.value == "turbo") { rate = "-1"; skip = "1"; }
				else if (qc.command.value == "max") { rate = "-2"; skip = "1"; }
				changes.push_back({fe::settings::Change::Set, "EmuCore/Speedhacks/EECycleRate", rate});
				changes.push_back({fe::settings::Change::Set, "EmuCore/Speedhacks/EECycleSkip", skip});
			}
			else if (qc.command.id == "upscale_multiplier")
			{
				caliza::settings::ResolutionWrite resolution_write;
				std::string resolution_error;
				if (!caliza::settings::ResolutionWriteForRenderer(RuntimeRendererKind(), qc.command.value, &resolution_write, &resolution_error))
				{
					PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed,
						resolution_error.empty() ? "Unsupported resolution for this renderer" : resolution_error);
					return;
				}
				changes.push_back({fe::settings::Change::Set, "upscale_multiplier", resolution_write.upscale_multiplier});
				if (resolution_write.write_pgs_super_sampling)
					changes.push_back({fe::settings::Change::Set, "pgsSuperSampling", resolution_write.pgs_super_sampling});
			}
			else
			{
				const caliza::settings::RendererKind active_renderer = RuntimeRendererKind();

				const caliza::settings::SettingDef* def = caliza::settings::FindSettingByKey(qc.command.id);
				if (!def)
				{
					PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, "Unknown setting");
					return;
				}
				if (def->presentation == caliza::settings::Presentation::Hidden ||
					def->ui_tier == caliza::settings::UiTier::Hidden)
				{
					PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, "Hidden setting");
					return;
				}
				if (!caliza::settings::HasRenderer(def->renderer_mask, caliza::settings::RendererMaskFor(active_renderer)))
				{
					PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, "Not supported on active renderer");
					return;
				}
				const caliza::settings::ValidationResult validation = caliza::settings::ValidateValue(*def, qc.command.value);
				if (!validation.ok)
				{
					PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed,
						validation.error.empty() ? "Invalid value" : validation.error);
					return;
				}
				if (def->id == "display.upscale-multiplier")
				{
					if (active_renderer == caliza::settings::RendererKind::Software && validation.normalized != "1")
					{
						PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed,
							"Software rendering is fixed at 1x");
						return;
					}
					if (active_renderer == caliza::settings::RendererKind::ParallelGS)
					{
						caliza::settings::ResolutionPgsWrite pgs_write;
						std::string translate_err;
						if (!caliza::settings::ResolutionPgsWriteForChoice(validation.normalized, &pgs_write, &translate_err))
						{
							PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed,
								translate_err.empty() ? "Invalid paraLLEl-GS resolution" : translate_err);
							return;
						}
						changes.push_back({fe::settings::Change::Set, "upscale_multiplier", pgs_write.upscale_multiplier});
						changes.push_back({fe::settings::Change::Set, "pgsSuperSampling", pgs_write.pgs_super_sampling});
					}
					else
					{
						changes.push_back({fe::settings::Change::Set, def->compatibility_key, validation.normalized});
					}
				}
				else
				{
					changes.push_back({fe::settings::Change::Set, def->compatibility_key, validation.normalized});
				}
			}
			if (!fe::settings::EditSettingsFile(target, "# Caliza game settings", changes, what, error))
			{
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, error.empty() ? "Save failed" : error);
				return;
			}
			orbis_reload_gs_ini_cpu();
			std::printf("[pause] quick setting %s=%s applied (%s)\n", qc.command.id.c_str(), qc.command.value.c_str(), target.c_str());
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded, "Applied & saved");
			return;
		}
		case caliza::CommandType::LaunchSmartTune:
		{
			if (OrbisSmartTuneIsRunning())
			{
				OrbisSmartTuneCancel();
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded, "Auto-tune cancelled");
			}
			else
			{
				OrbisSmartTuneStartFromMenu();
				PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded, "Auto-tune started");
			}
			return;
		}
		case caliza::CommandType::ReturnToLibrary:
		{
			const bool tune_settled = OrbisSmartTuneCancelAndWait(5000);
			if (!tune_settled)
			{
				std::printf("[pause] auto-tune did not settle before returning to the library\n");
				std::fflush(stdout);
			}
			if (VMManager::HasValidVM())
			{
				const std::string serial = VMManager::GetDiscSerial();
				if (s_unflushed_play_seconds >= 5.0)
				{
					FlushPlaytimeSeconds(serial, static_cast<uint64_t>(s_unflushed_play_seconds));
					s_unflushed_play_seconds = 0.0;
				}
				// Guard: skip overwriting Auto-save if played < 90s since boot/load (unless no Auto-save exists yet).
				const std::string auto_p = VMManager::GetSaveStateFileName(serial.c_str(), VMManager::GetDiscCRC(), -1, false);
				const bool has_existing = !auto_p.empty() && FileSystem::FileExists(auto_p.c_str());
				if (s_active_play_seconds >= kAutoSaveGraceSeconds || !has_existing)
				{
					bool auto_failed = false;
					VMManager::SaveStateToSlot(-1, false, [&](const std::string&) { auto_failed = true; });
					if (!auto_failed)
						CaptureSlotThumbnail(auto_p);
				}
			}
			if (MTGS::IsOpen())
				MTGS::RunOnGSThread([] { MTGS::SetRunIdle(false); });
			std::printf("[pause] returning to library\n");
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Succeeded, "Returning");
			OrbisBackToMenuCpu();
			return;
		}
		default:
			std::printf("[pause] command %d error: unsupported\n", static_cast<int>(qc.command.type));
			std::fflush(stdout);
			PushEvent(qc.id, qc.command.type, caliza::CommandStatus::Failed, "Unsupported");
			return;
	}
}
} // namespace

void OrbisPauseMenuPumpCpu()
{
	for (;;)
	{
		QueuedCommand qc;
		{
			std::lock_guard<std::mutex> lock(s_cmd_mtx);
			if (s_commands.empty())
				break;
			qc = s_commands.front();
			s_commands.pop_front();
		}
		ExecuteCommand(qc);
	}

	// Publish the VM status. The title is cached by serial: GetTitle walks the game list.
	caliza::VmStatus vm;
	vm.state = MapVmState(VMManager::GetState());
	const bool valid = VMManager::HasValidVM();
	vm.can_save = valid && (vm.state == caliza::VmState::Running || vm.state == caliza::VmState::Paused);
	if (valid && vm.state == caliza::VmState::Running && !s_hint_shown.exchange(true, std::memory_order_acq_rel))
	{
		std::string label;
		{
			std::lock_guard<std::mutex> lock(s_state_mtx);
			label = s_trigger_label;
		}
		std::string msg = "MENU: " + label;
		for (char& c : msg)
			if (c >= 'a' && c <= 'z')
				c = static_cast<char>(c - 'a' + 'A');
		OrbisOSDLabelDuration(msg.c_str(), 240);
		std::printf("[pause] startup hint shown: %s\n", msg.c_str());
		std::fflush(stdout);
	}
	static std::string s_serial;
	static u32 s_crc = 0;
	static std::string s_title;
	const std::string serial = valid ? VMManager::GetDiscSerial() : std::string();
	const u32 crc = valid ? VMManager::GetDiscCRC() : 0;
	if (serial != s_serial || crc != s_crc)
	{
		if (!s_serial.empty() && s_unflushed_play_seconds >= 5.0)
			FlushPlaytimeSeconds(s_serial, static_cast<uint64_t>(s_unflushed_play_seconds));
		s_active_play_seconds = 0.0;
		s_since_autosave_seconds = 0.0;
		s_unflushed_play_seconds = 0.0;
		s_serial = serial;
		s_crc = crc;
		s_title = valid ? VMManager::GetTitle(true) : std::string();
		if (s_title.empty())
			s_title = serial;
		s_slots_dirty.store(true, std::memory_order_release);
	}
	vm.title = s_title;

	// Track active gameplay time, flush playtime periodically, and run 10-minute smart Auto-Save.
	const auto now = std::chrono::steady_clock::now();
	const double dt_cpu = std::clamp(std::chrono::duration<double>(now - s_last_pump_time).count(), 0.0, 2.0);
	s_last_pump_time = now;
	if (valid && vm.state == caliza::VmState::Running)
	{
		s_active_play_seconds += dt_cpu;
		s_since_autosave_seconds += dt_cpu;
		s_unflushed_play_seconds += dt_cpu;
		if (s_unflushed_play_seconds >= kPlaytimeFlushSeconds && !serial.empty())
		{
			FlushPlaytimeSeconds(serial, static_cast<uint64_t>(s_unflushed_play_seconds));
			s_unflushed_play_seconds = 0.0;
		}
		if (s_active_play_seconds >= kAutoSaveGraceSeconds && s_since_autosave_seconds >= kAutoSaveIntervalSeconds &&
			!s_view_visible.load(std::memory_order_acquire))
		{
			s_since_autosave_seconds = 0.0;
			bool auto_failed = false;
			VMManager::SaveStateToSlot(-1, false, [&](const std::string&) { auto_failed = true; });
			if (!auto_failed)
			{
				const std::string p2s = VMManager::GetSaveStateFileName(serial.c_str(), crc, -1, false);
				CaptureSlotThumbnail(p2s);
				s_slots_dirty.store(true, std::memory_order_release);
				OrbisOSDLabel("AUTO-SAVED");
				std::printf("[pause] periodic auto-save completed for %s\n", serial.c_str());
				std::fflush(stdout);
			}
		}
	}

	// Slot scan: cached, refreshed on demand (dirty), on menu open and throttled while open.
	static std::vector<caliza::PauseSlotInfo> s_cached_slots;
	static bool s_slots_view_was_visible = false;
	static std::chrono::steady_clock::time_point s_next_slot_scan{};
	const bool slots_view_visible = s_view_visible.load(std::memory_order_acquire);
	const bool slots_open_transition = slots_view_visible && !s_slots_view_was_visible;
	s_slots_view_was_visible = slots_view_visible;
	if (!valid)
	{
		s_cached_slots.clear();
		s_slots_dirty.store(true, std::memory_order_release);
	}
	else if (s_slots_dirty.exchange(false, std::memory_order_acq_rel) || slots_open_transition ||
		(slots_view_visible && now >= s_next_slot_scan))
	{
		s_cached_slots = ScanSlots(serial, crc);
		s_next_slot_scan = now + std::chrono::seconds(2);
	}
	bool any_loadable = false;
	uint32_t occupied_mask = 0;
	for (const caliza::PauseSlotInfo& info : s_cached_slots)
	{
		if (!info.occupied)
			continue;
		any_loadable = true;
		if (info.slot >= caliza::PauseMenu::kMinSlot && info.slot <= caliza::PauseMenu::kMaxSlot)
			occupied_mask |= (1u << static_cast<unsigned>(info.slot));
	}
	vm.can_load = valid && any_loadable;
	vm.occupied_slots = valid ? occupied_mask : 0u;

	if (valid)
		OrbisDiscStatus(&vm.disc_index, &vm.disc_count, &vm.disc_label);

	const caliza::PauseQuickSettings quick = ReadCurrentQuickSettings();
	{
		std::lock_guard<std::mutex> lock(s_state_mtx);
		s_vm = vm;
		s_quick_settings = quick;
		s_slots = s_cached_slots;
	}
}

// -------------------------------------------------------------------------------------------------
// Pad thread.
// -------------------------------------------------------------------------------------------------
namespace
{
// ScePad bits as the rest of the port reads them (orbis-shims/OrbisPadMap.h).
constexpr uint32_t kBitUp = 0x00000010u;
constexpr uint32_t kBitRight = 0x00000020u;
constexpr uint32_t kBitDown = 0x00000040u;
constexpr uint32_t kBitLeft = 0x00000080u;
constexpr uint32_t kBitL2 = 0x00000100u;
constexpr uint32_t kBitR2 = 0x00000200u;
constexpr uint32_t kBitL1 = 0x00000400u;
constexpr uint32_t kBitR1 = 0x00000800u;
constexpr uint32_t kBitTriangle = 0x00001000u;
constexpr uint32_t kBitCircle = 0x00002000u;
constexpr uint32_t kBitCross = 0x00004000u;
constexpr uint32_t kBitSquare = 0x00008000u;
constexpr uint8_t kStickLo = 80;
constexpr uint8_t kStickHi = 176;

bool AllPadInputsUp(const OrbisPausePadState& pad)
{
	return pad.buttons == 0 && pad.l2 == 0 && pad.r2 == 0 && pad.touch == 0;
}

bool PauseTriggerHolding(orbis_padmap::PauseTrigger trigger, const orbis_padmap::ComboState& s)
{
	switch (trigger)
	{
		case orbis_padmap::PT_L3_R3:
			return (s.buttons & 0x00000006u) == 0x00000006u;
		case orbis_padmap::PT_TOUCHPAD:
		case orbis_padmap::PT_TOUCHPAD_HOLD:
			return (s.buttons & 0x40100000u) != 0;
		case orbis_padmap::PT_L3_R3_L1:
			return (s.buttons & 0x00000406u) == 0x00000406u;
		case orbis_padmap::PT_L1_R1_TOUCHPAD:
			return (s.buttons & 0x00000C00u) == 0x00000C00u && (s.buttons & 0x40100000u) != 0;
		case orbis_padmap::PT_OPTIONS_HOLD:
			return (s.buttons & 0x00000008u) != 0;
		default:
			return false;
	}
}
} // namespace

bool OrbisPauseMenuPadTick(const OrbisPausePadState& pad, const orbis_padmap::Config& cfg, long long now_ms, double dt,
	uint32_t* out_suppress_bits, uint32_t* out_inject_bits)
{
	if (out_suppress_bits)
		*out_suppress_bits = 0;
	if (out_inject_bits)
		*out_inject_bits = 0;

	if (s_reset_requested.exchange(false, std::memory_order_acq_rel))
	{
		// The menu model and all pad-thread state belong to one VM run; reset them here, on the
		// pad thread that owns them, never directly from another thread.
		s_menu.Reset();
		s_pause_watch.Reset();
		s_open_release_wait = false;
		s_close_capture = false;
		s_opened_combo.clear();
	}

	// Publish the active trigger label for the startup hint and quick settings (pad thread owns cfg).
	{
		const char* label = orbis_padmap::PauseTriggerLabel(cfg.pause_trigger);
		std::lock_guard<std::mutex> lock(s_state_mtx);
		if (label && s_trigger_label != label)
			s_trigger_label = label;
	}

	caliza::VmStatus vm;
	caliza::PauseQuickSettings quick;
	std::vector<caliza::PauseSlotInfo> slots;
	{
		std::lock_guard<std::mutex> lock(s_state_mtx);
		vm = s_vm;
		quick = s_quick_settings;
		slots = s_slots;
	}
	s_menu.SetQuickSettings(quick);
	s_menu.SetSlots(slots);

	std::vector<caliza::CommandEvent> events;
	{
		std::lock_guard<std::mutex> lock(s_evt_mtx);
		while (!s_events.empty())
		{
			events.push_back(s_events.front());
			s_events.pop_front();
		}
	}

	orbis_padmap::ComboState cs;
	cs.buttons = pad.buttons;
	cs.l2 = pad.l2;
	cs.r2 = pad.r2;
	cs.touch = pad.touch;
	const orbis_padmap::PauseTriggerResult trig =
		s_pause_watch.Update(cfg.pause_trigger, cs, now_ms, s_menu.IsOpen() || s_close_capture);
	const bool pause_fired = trig.fired;
	const bool trigger_holding = PauseTriggerHolding(cfg.pause_trigger, cs);

	caliza::Input in;
	in.up = (pad.buttons & kBitUp) != 0 || pad.ly < kStickLo;
	in.down = (pad.buttons & kBitDown) != 0 || pad.ly > kStickHi;
	in.left = (pad.buttons & kBitLeft) != 0 || pad.lx < kStickLo;
	in.right = (pad.buttons & kBitRight) != 0 || pad.lx > kStickHi;
	in.cross = (pad.buttons & kBitCross) != 0;
	in.circle = (pad.buttons & kBitCircle) != 0;
	in.square = (pad.buttons & kBitSquare) != 0;
	in.triangle = (pad.buttons & kBitTriangle) != 0;
	in.l1 = (pad.buttons & kBitL1) != 0;
	in.r1 = (pad.buttons & kBitR1) != 0;
	in.l2 = (pad.buttons & kBitL2) != 0 || pad.l2 >= 200u;
	in.r2 = (pad.buttons & kBitR2) != 0 || pad.r2 >= 200u;

	if (!s_menu.IsOpen() && !s_close_capture && pause_fired &&
		(vm.state == caliza::VmState::Running || vm.state == caliza::VmState::Paused))
	{
		s_opened_combo = orbis_padmap::PauseTriggerLabel(cfg.pause_trigger);
		std::printf("[pause] opened (trigger: %s [%s], title: %s)\n", s_opened_combo.c_str(),
			orbis_padmap::PauseTriggerName(cfg.pause_trigger),
			vm.title.empty() ? "unknown" : vm.title.c_str());
		std::fflush(stdout);
		s_menu.Open(vm.title);
		s_open_release_wait = true;
	}

	if (s_open_release_wait)
	{
		if (AllPadInputsUp(pad))
			s_open_release_wait = false;
		else
			in.options = true; // keep PauseMenu in m_wait_release until every opening button is released
	}
	else if (s_menu.IsOpen())
	{
		if (trigger_holding)
			in = caliza::Input{}; // holding the pause trigger to close must not also navigate or cycle slots
		in.options = pause_fired;
	}

	const bool was_open = s_menu.IsOpen();
	s_menu.Tick(vm, events, in, dt);
	const bool open = s_menu.IsOpen();

	// Publish the view when anything visible changed.
	const caliza::PauseMenuView view = s_menu.BuildView();
	static uint64_t s_published_revision = 0;
	static bool s_published_open = false;
	if (view.revision != s_published_revision || view.open != s_published_open)
	{
		s_published_revision = view.revision;
		s_published_open = view.open;
		{
			std::lock_guard<std::mutex> lock(s_state_mtx);
			s_view = view;
		}
		s_view_revision.store(view.revision, std::memory_order_release);
		s_view_visible.store(view.open, std::memory_order_release);
	}

	// Input capture: while the menu is open everything is the menu's. After it closes, any button,
	// trigger or touch still held (the press that closed it) must not reach the game either;
	// capture ends only when every input is released.
	if (!open && was_open)
	{
		const std::string& reason = s_menu.LastCloseReason();
		const std::string trigger = s_opened_combo.empty()
			? std::string(orbis_padmap::PauseTriggerLabel(cfg.pause_trigger))
			: s_opened_combo;
		std::printf("[pause] closed (reason: %s, trigger: %s)\n",
			reason.empty() ? "close" : reason.c_str(), trigger.c_str());
		std::fflush(stdout);
		s_open_release_wait = false;
		s_close_capture = true;
	}
	if (s_close_capture && AllPadInputsUp(pad))
		s_close_capture = false;
	if (!open && !s_close_capture)
	{
		if (out_suppress_bits)
			*out_suppress_bits = trig.suppress_bits;
		if (out_inject_bits)
			*out_inject_bits = trig.inject_bits;
	}
	return open || s_close_capture;
}

void OrbisPauseMenuReset()
{
	// The pad-thread state is reset by the pad thread itself on its next tick (it owns the menu
	// model, the trigger watch and the capture state); everything else is safe to clear here.
	s_reset_requested.store(true, std::memory_order_release);
	s_hint_shown.store(false, std::memory_order_release);
	s_active_play_seconds = 0.0;
	s_since_autosave_seconds = 0.0;
	s_unflushed_play_seconds = 0.0;
	s_last_pump_time = std::chrono::steady_clock::now();
	s_slots_dirty.store(true, std::memory_order_release);
	{
		std::lock_guard<std::mutex> lock(s_cmd_mtx);
		s_commands.clear();
	}
	{
		std::lock_guard<std::mutex> lock(s_evt_mtx);
		s_events.clear();
	}
	{
		std::lock_guard<std::mutex> lock(s_state_mtx);
		s_vm = caliza::VmStatus();
		s_quick_settings = caliza::PauseQuickSettings();
		s_slots.clear();
		s_view = caliza::PauseMenuView();
	}
	s_view_visible.store(false, std::memory_order_release);
}

// -------------------------------------------------------------------------------------------------
// GS thread: the panel's pixels and the draw. Composition happens only when the published view's
// revision changes (a navigation edge, a toast, the dialog), never per frame; the upload runs
// outside the swapchain's render pass (OrbisPauseMenuPrepare, as OrbisPreparePanels does for the
// other panels) and only the alpha-blended draws happen inside it.
// -------------------------------------------------------------------------------------------------
#ifdef ORBIS_VULKAN

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "ps5/frontend/third_party/stb_truetype.h"

// The frontend's embedded fonts (fe_ps5.cpp): PCSX2's Roboto (Apache-2.0) and PromptFont (OFL-1.1).
extern "C" const uint8_t fe_font_text[], fe_font_text_end[], fe_font_icons[], fe_font_icons_end[];

// GSDeviceVK.cpp: alpha-blends a texture over the frame inside the open present pass.
void OrbisVkPresentBlend(GSTexture* tex, const GSVector4& sRect, const GSVector4& dRect);

namespace
{
// The Estratos palette (caliza/native/estratos_theme.h), as 0xAABBGGRR straight-alpha pixels.
constexpr uint32_t kVoid = 0xF40E0403u;     // 03040E, a few points under opaque so the frame reads
constexpr uint32_t kVoidTop = 0xF4260807u;  // 070826
constexpr uint32_t kText = 0xFFFFF5F2u;     // F2F5FF
constexpr uint32_t kTextDim = 0xFFDAACA3u;  // A3ACDA
constexpr uint32_t kTextFaint = 0xFFAA766Du;// 6D76AA
constexpr uint32_t kIce = 0xFFFFE7A5u;      // A5E7FF
constexpr uint32_t kFocus = 0xFFFF956Fu;    // 6F95FF
constexpr uint32_t kAmber = 0xFF92D0FFu;    // FFD092
constexpr uint32_t kDanger = 0xFF9E8FFFu;   // FF8F9E
constexpr uint32_t kGlass = 0xFFFFB0A9u;    // A9B0FF
constexpr uint32_t kLine = 0x4DFF9B8Cu;     // 8C9BFF at ~0.30

uint32_t WithAlpha(uint32_t color, float alpha)
{
	const uint32_t a = static_cast<uint32_t>(std::lround(alpha * 255.0f)) & 0xffu;
	return (color & 0x00FFFFFFu) | (a << 24);
}

uint32_t RgbA(uint32_t rgb, float alpha)
{
	const uint32_t r = (rgb >> 16) & 0xffu, g = (rgb >> 8) & 0xffu, b = rgb & 0xffu;
	const uint32_t a = static_cast<uint32_t>(std::lround(alpha * 255.0f)) & 0xffu;
	return (a << 24) | (b << 16) | (g << 8) | r;
}

struct PanelFont
{
	stbtt_fontinfo info;
	bool ok = false;
};

PanelFont s_text_font, s_icon_font;

void EnsureFonts()
{
	static bool s_tried = false;
	if (s_tried)
		return;
	s_tried = true;
	const int text_off = stbtt_GetFontOffsetForIndex(fe_font_text, 0);
	const int icon_off = stbtt_GetFontOffsetForIndex(fe_font_icons, 0);
	s_text_font.ok = text_off >= 0 && stbtt_InitFont(&s_text_font.info, fe_font_text, text_off) != 0;
	s_icon_font.ok = icon_off >= 0 && stbtt_InitFont(&s_icon_font.info, fe_font_icons, icon_off) != 0;
	if (!s_text_font.ok)
		std::printf("[pause] text font unreadable: the menu will not draw\n");
}

uint32_t NextCp(const char*& s)
{
	const unsigned char c = static_cast<unsigned char>(*s);
	if (c < 0x80)
	{
		s++;
		return c;
	}
	int extra = (c >= 0xF0) ? 3 : (c >= 0xE0) ? 2 : (c >= 0xC0) ? 1 : -1;
	if (extra < 0)
	{
		s++;
		return 0xFFFD;
	}
	uint32_t cp = c & (0x3F >> extra);
	s++;
	for (int i = 0; i < extra; i++)
	{
		const unsigned char cc = static_cast<unsigned char>(*s);
		if ((cc & 0xC0) != 0x80)
			return 0xFFFD;
		cp = (cp << 6) | (cc & 0x3F);
		s++;
	}
	return cp;
}

struct Bitmap
{
	std::vector<uint32_t> px;
	int w = 0, h = 0;

	void Resize(int width, int height)
	{
		w = width;
		h = height;
		px.assign(static_cast<size_t>(w) * h, 0u);
	}
};

// Straight-alpha "over" of src onto dst, per channel.
void BlendPixel(Bitmap& bmp, int x, int y, uint32_t rgb, float alpha)
{
	if (x < 0 || y < 0 || x >= bmp.w || y >= bmp.h || alpha <= 0.0f)
		return;
	uint32_t& dst = bmp.px[static_cast<size_t>(y) * bmp.w + x];
	const float da = ((dst >> 24) & 0xffu) / 255.0f;
	const float sa = std::min(1.0f, alpha);
	const float out_a = sa + da * (1.0f - sa);
	if (out_a <= 0.0f)
		return;
	const float sr = (rgb & 0xffu) / 255.0f, sg = ((rgb >> 8) & 0xffu) / 255.0f, sb = ((rgb >> 16) & 0xffu) / 255.0f;
	const float dr = (dst & 0xffu) / 255.0f, dg = ((dst >> 8) & 0xffu) / 255.0f, db = ((dst >> 16) & 0xffu) / 255.0f;
	const float orr = (sr * sa + dr * da * (1.0f - sa)) / out_a;
	const float org = (sg * sa + dg * da * (1.0f - sa)) / out_a;
	const float orb = (sb * sa + db * da * (1.0f - sa)) / out_a;
	const uint32_t a8 = static_cast<uint32_t>(std::lround(out_a * 255.0f));
	const uint32_t r8 = static_cast<uint32_t>(std::lround(std::min(1.0f, orr) * 255.0f));
	const uint32_t g8 = static_cast<uint32_t>(std::lround(std::min(1.0f, org) * 255.0f));
	const uint32_t b8 = static_cast<uint32_t>(std::lround(std::min(1.0f, orb) * 255.0f));
	dst = (a8 << 24) | (b8 << 16) | (g8 << 8) | r8;
}

// Rasterises and blends `utf8` at (x, baseline); returns the advance width. `letterspace` is extra
// pixels between glyphs. Only glyphs the font has are drawn.
float DrawText(Bitmap& bmp, PanelFont& font, const char* utf8, float x, float baseline, float px, uint32_t color,
	float letterspace = 0.0f)
{
	if (!font.ok || !utf8 || !*utf8)
		return 0.0f;
	const float scale = stbtt_ScaleForMappingEmToPixels(&font.info, px);
	const float alpha = ((color >> 24) & 0xffu) / 255.0f;
	const uint32_t rgb = color & 0x00FFFFFFu;
	float pen = x;
	uint32_t prev = 0;
	const char* p = utf8;
	while (*p)
	{
		const uint32_t cp = NextCp(p);
		if (prev)
			pen += stbtt_GetCodepointKernAdvance(&font.info, static_cast<int>(prev), static_cast<int>(cp)) * scale;
		int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		const float sub = pen - std::floor(pen);
		stbtt_GetCodepointBitmapBoxSubpixel(&font.info, static_cast<int>(cp), scale, scale, sub, 0, &x0, &y0, &x1, &y1);
		const int gw = x1 - x0, gh = y1 - y0;
		if (gw > 0 && gh > 0)
		{
			std::vector<uint8_t> tmp(static_cast<size_t>(gw) * gh);
			stbtt_MakeCodepointBitmapSubpixel(&font.info, tmp.data(), gw, gh, gw, scale, scale, sub, 0, static_cast<int>(cp));
			const int ox = static_cast<int>(std::floor(pen)) + x0;
			const int oy = static_cast<int>(std::lround(baseline)) + y0;
			for (int yy = 0; yy < gh; yy++)
				for (int xx = 0; xx < gw; xx++)
				{
					const float c = tmp[static_cast<size_t>(yy) * gw + xx] / 255.0f * alpha;
					if (c > 0.0f)
						BlendPixel(bmp, ox + xx, oy + yy, rgb, c);
				}
		}
		int advance = 0, lsb = 0;
		stbtt_GetCodepointHMetrics(&font.info, static_cast<int>(cp), &advance, &lsb);
		pen += advance * scale + letterspace;
		prev = cp;
	}
	return pen - x;
}

float MeasureText(PanelFont& font, const char* utf8, float px, float letterspace = 0.0f)
{
	if (!font.ok || !utf8)
		return 0.0f;
	const float scale = stbtt_ScaleForMappingEmToPixels(&font.info, px);
	float pen = 0.0f;
	uint32_t prev = 0;
	const char* p = utf8;
	while (*p)
	{
		const uint32_t cp = NextCp(p);
		if (prev)
			pen += stbtt_GetCodepointKernAdvance(&font.info, static_cast<int>(prev), static_cast<int>(cp)) * scale;
		int advance = 0, lsb = 0;
		stbtt_GetCodepointHMetrics(&font.info, static_cast<int>(cp), &advance, &lsb);
		pen += advance * scale + letterspace;
		prev = cp;
	}
	return pen;
}

// `text` truncated with an ellipsis to fit `max_w` at `px`.
std::string FitText(PanelFont& font, const std::string& text, float px, float max_w)
{
	if (MeasureText(font, text.c_str(), px) <= max_w)
		return text;
	std::string out = text;
	while (!out.empty())
	{
		out.pop_back();
		if (MeasureText(font, (out + "\xE2\x80\xA6").c_str(), px) <= max_w) // U+2026
			return out + "\xE2\x80\xA6";
	}
	return text;
}

// Rounded-rect signed distance, positive outside.
float RoundRectSd(float px, float py, float cx, float cy, float hw, float hh, float r)
{
	const float qx = std::fabs(px - cx) - (hw - r);
	const float qy = std::fabs(py - cy) - (hh - r);
	const float ax = std::max(qx, 0.0f), ay = std::max(qy, 0.0f);
	return std::sqrt(ax * ax + ay * ay) + std::min(std::max(qx, qy), 0.0f) - r;
}

void FillRoundRect(Bitmap& bmp, float x, float y, float w, float h, float radius, uint32_t color)
{
	const float alpha = ((color >> 24) & 0xffu) / 255.0f;
	const uint32_t rgb = color & 0x00FFFFFFu;
	const int x0 = std::max(0, static_cast<int>(std::floor(x)) - 1);
	const int y0 = std::max(0, static_cast<int>(std::floor(y)) - 1);
	const int x1 = std::min(bmp.w, static_cast<int>(std::ceil(x + w)) + 1);
	const int y1 = std::min(bmp.h, static_cast<int>(std::ceil(y + h)) + 1);
	const float cx = x + w * 0.5f, cy = y + h * 0.5f;
	for (int yy = y0; yy < y1; yy++)
		for (int xx = x0; xx < x1; xx++)
		{
			const float sd = RoundRectSd(xx + 0.5f, yy + 0.5f, cx, cy, w * 0.5f, h * 0.5f, radius);
			const float cover = std::min(1.0f, std::max(0.0f, 0.5f - sd));
			if (cover > 0.0f)
				BlendPixel(bmp, xx, yy, rgb, alpha * cover);
		}
}

void StrokeRoundRect(Bitmap& bmp, float x, float y, float w, float h, float radius, float width, uint32_t color)
{
	const float alpha = ((color >> 24) & 0xffu) / 255.0f;
	const uint32_t rgb = color & 0x00FFFFFFu;
	const int x0 = std::max(0, static_cast<int>(std::floor(x)) - 2);
	const int y0 = std::max(0, static_cast<int>(std::floor(y)) - 2);
	const int x1 = std::min(bmp.w, static_cast<int>(std::ceil(x + w)) + 2);
	const int y1 = std::min(bmp.h, static_cast<int>(std::ceil(y + h)) + 2);
	const float cx = x + w * 0.5f, cy = y + h * 0.5f;
	for (int yy = y0; yy < y1; yy++)
		for (int xx = x0; xx < x1; xx++)
		{
			const float sd = std::fabs(RoundRectSd(xx + 0.5f, yy + 0.5f, cx, cy, w * 0.5f, h * 0.5f, radius)) - width * 0.5f;
			const float cover = std::min(1.0f, std::max(0.0f, 0.5f - sd));
			if (cover > 0.0f)
				BlendPixel(bmp, xx, yy, rgb, alpha * cover);
		}
}

// PromptFont's PlayStation glyphs, as fe_text.h names them.
constexpr const char* kIconCross = "\xE2\x87\xA3";
constexpr const char* kIconCircle = "\xE2\x87\xA2";

struct PanelLayout
{
	float scale = 1.0f; // window height / 1080
	float pad = 72.0f;  // content x, scaled
	float row_x = 60.0f;
	float row_w = 588.0f;
	float row_h = 84.0f;
	float rows_y = 270.0f;
	float content_w = 560.0f; // text measure width
	float S(float v) const { return v * scale; }
};

bool LoadSlotThumbnail(const std::string& path, int& out_w, int& out_h, std::vector<uint32_t>& out_px)
{
	out_w = out_h = 0;
	out_px.clear();
	if (path.empty())
		return false;
	FILE* f = std::fopen(path.c_str(), "rb");
	if (!f)
		return false;
	uint8_t hdr[8];
	if (std::fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || std::memcmp(hdr, "CALT", 4) != 0)
	{
		std::fclose(f);
		return false;
	}
	const int w = static_cast<int>(hdr[4]) | (static_cast<int>(hdr[5]) << 8);
	const int h = static_cast<int>(hdr[6]) | (static_cast<int>(hdr[7]) << 8);
	if (w <= 0 || h <= 0 || w > 1024 || h > 1024)
	{
		std::fclose(f);
		return false;
	}
	out_px.resize(static_cast<size_t>(w) * h);
	const size_t bytes = out_px.size() * 4;
	const bool ok = std::fread(out_px.data(), 1, bytes, f) == bytes;
	std::fclose(f);
	if (!ok)
	{
		out_px.clear();
		return false;
	}
	out_w = w;
	out_h = h;
	return true;
}

struct CachedThumb
{
	std::string path;
	time_t mtime = 0;
	off_t bytes = 0;
	int w = 0;
	int h = 0;
	std::vector<uint32_t> px;
};

const CachedThumb* LoadSlotThumbnailCached(const std::string& path)
{
	if (path.empty())
		return nullptr;
	struct stat st{};
	if (stat(path.c_str(), &st) != 0)
		return nullptr;
	static std::map<std::string, CachedThumb> s_cache;
	auto it = s_cache.find(path);
	if (it != s_cache.end() && it->second.mtime == st.st_mtime && it->second.bytes == st.st_size)
		return &it->second;
	CachedThumb entry;
	entry.path = path;
	entry.mtime = st.st_mtime;
	entry.bytes = st.st_size;
	if (!LoadSlotThumbnail(path, entry.w, entry.h, entry.px))
		return nullptr;
	if (s_cache.size() >= 16)
		s_cache.erase(s_cache.begin());
	return &s_cache.insert_or_assign(path, std::move(entry)).first->second;
}

void BlitThumbRounded(Bitmap& bmp, float dx0, float dy0, float dw, float dh, float radius,
	int sw, int sh, const uint32_t* spx)
{
	const int x0 = std::max(0, static_cast<int>(std::floor(dx0)));
	const int y0 = std::max(0, static_cast<int>(std::floor(dy0)));
	const int x1 = std::min(bmp.w, static_cast<int>(std::ceil(dx0 + dw)));
	const int y1 = std::min(bmp.h, static_cast<int>(std::ceil(dy0 + dh)));
	const float cx = dx0 + dw * 0.5f;
	const float cy = dy0 + dh * 0.5f;
	for (int y = y0; y < y1; y++)
	{
		const float fy = std::clamp((static_cast<float>(y) + 0.5f - dy0) / std::max(1.0f, dh), 0.0f, 1.0f);
		const int sy = std::min(sh - 1, static_cast<int>(fy * sh));
		for (int x = x0; x < x1; x++)
		{
			const float sd = RoundRectSd(x + 0.5f, y + 0.5f, cx, cy, dw * 0.5f, dh * 0.5f, radius);
			const float cover = std::min(1.0f, std::max(0.0f, 0.5f - sd));
			if (cover <= 0.0f)
				continue;
			const float fx = std::clamp((static_cast<float>(x) + 0.5f - dx0) / std::max(1.0f, dw), 0.0f, 1.0f);
			const int sx = std::min(sw - 1, static_cast<int>(fx * sw));
			BlendPixel(bmp, x, y, spx[sy * sw + sx], cover);
		}
	}
}

// The whole panel, recomposed on a view revision change. Layout follows the Estratos pause scene:
// anchored left, the game visible to the right, rows with a glass focus plate, the prompts in a
// stable strip at the bottom.
void ComposePanel(Bitmap& bmp, const caliza::PauseMenuView& view, int height)
{
	EnsureFonts();
	const float scale = static_cast<float>(height) / 1080.0f;
	PanelLayout L;
	L.scale = scale;
	const bool wide = view.in_save_states;
	const int w = static_cast<int>(std::lround((wide ? 1360.0f : 800.0f) * scale));
	bmp.Resize(w, height);

	// The backing: near-opaque void at the left edge, fading out before the texture's right edge,
	// so the composed panel's end is not a hard vertical line over the game.
	const float solid = (wide ? 1160.0f : 470.0f) * scale;
	const float fade_end = (wide ? 1340.0f : 780.0f) * scale;
	for (int y = 0; y < bmp.h; y++)
	{
		const float t = static_cast<float>(y) / std::max(1, bmp.h - 1);
		const auto mixc = [](uint32_t a, uint32_t b, float f) {
			const uint32_t r = static_cast<uint32_t>(std::lround((a & 0xffu) * (1.0f - f) + (b & 0xffu) * f));
			const uint32_t g = static_cast<uint32_t>(
				std::lround(((a >> 8) & 0xffu) * (1.0f - f) + ((b >> 8) & 0xffu) * f));
			const uint32_t bl = static_cast<uint32_t>(
				std::lround(((a >> 16) & 0xffu) * (1.0f - f) + ((b >> 16) & 0xffu) * f));
			return (bl << 16) | (g << 8) | r;
		};
		const uint32_t rgb = mixc(kVoidTop, kVoid, t);
		for (int x = 0; x < bmp.w; x++)
		{
			float a = 0.0f;
			if (x < solid)
				a = 0.95f;
			else if (x < fade_end)
				a = 0.95f * (1.0f - (x - solid) / (fade_end - solid));
			if (a > 0.0f)
				BlendPixel(bmp, x, y, rgb, a);
		}
	}

	const float pad = L.S(L.pad);
	// Eyebrow, title, status.
	DrawText(bmp, s_text_font, "CALIZA", pad, L.S(92.0f), L.S(20.0f), WithAlpha(kIce, 0.8f), L.S(7.0f));
	const std::string title = FitText(s_text_font, view.title.empty() ? "Game" : view.title, L.S(44.0f), L.S(wide ? 1050.0f : L.content_w));
	DrawText(bmp, s_text_font, title.c_str(), pad, L.S(164.0f), L.S(44.0f), kText);
	DrawText(bmp, s_text_font, view.subtitle.c_str(), pad, L.S(208.0f), L.S(22.0f), kTextDim);

	// Scrollable rows viewport (up to 7 rows visible at a time so labels stay crisp and never clip).
	constexpr int kVisibleRows = 7;
	const int total_rows = static_cast<int>(view.rows.size());
	int focused_idx = 0;
	for (int i = 0; i < total_rows; i++)
		if (view.rows[static_cast<size_t>(i)].focused)
			focused_idx = i;
	int first_row = 0;
	if (total_rows > kVisibleRows)
		first_row = std::clamp(focused_idx - kVisibleRows / 2, 0, total_rows - kVisibleRows);
	const int last_row = std::min(total_rows, first_row + kVisibleRows);

	const float row_x = L.S(L.row_x), row_w = L.S(L.row_w), row_h = L.S(L.row_h);
	float y = L.S(L.rows_y);
	for (int i = first_row; i < last_row; i++)
	{
		const caliza::PauseMenuRow& row = view.rows[static_cast<size_t>(i)];
		const float ry = y + L.S(4.0f);
		if (row.focused)
		{
			FillRoundRect(bmp, row_x, ry, row_w, row_h - L.S(8.0f), L.S(14.0f), WithAlpha(kGlass, 0.55f));
			FillRoundRect(bmp, row_x + L.S(2.0f), ry + L.S(12.0f), L.S(5.0f), row_h - L.S(32.0f), L.S(2.5f),
				WithAlpha(kFocus, 0.95f));
		}
		uint32_t label_color = kText;
		if (row.disabled)
			label_color = kTextFaint;
		else if (row.destructive)
			label_color = kDanger;
		const float text_x = row_x + L.S(32.0f);
		DrawText(bmp, s_text_font, row.label.c_str(), text_x, ry + L.S(38.0f), L.S(28.0f), label_color);
		if (!row.value.empty())
		{
			const float vw = MeasureText(s_text_font, row.value.c_str(), L.S(24.0f));
			DrawText(bmp, s_text_font, row.value.c_str(), row_x + row_w - L.S(26.0f) - vw, ry + L.S(38.0f), L.S(24.0f),
				row.focused ? kIce : kText);
		}
		if (!row.detail.empty())
			DrawText(bmp, s_text_font, FitText(s_text_font, row.detail, L.S(18.0f), row_w - L.S(56.0f)).c_str(),
				text_x, ry + L.S(66.0f), L.S(18.0f), row.disabled ? kTextFaint : kTextDim);
		y += row_h;
	}
	if (total_rows > kVisibleRows)
	{
		char pager[32];
		std::snprintf(pager, sizeof(pager), "%d / %d", focused_idx + 1, total_rows);
		const float pw = MeasureText(s_text_font, pager, L.S(18.0f));
		DrawText(bmp, s_text_font, pager, row_x + row_w - pw - L.S(12.0f), L.S(L.rows_y) - L.S(12.0f), L.S(18.0f), kTextDim);
	}

	// Estratos Preview Card on the right when browsing Save States (Slots 1-10 + Auto-save).
	if (view.in_save_states)
	{
		const float cx = L.S(692.0f);
		const float cy = L.S(274.0f);
		const float cw = L.S(548.0f);
		const float ch = L.S(480.0f);
		FillRoundRect(bmp, cx, cy, cw, ch, L.S(20.0f), WithAlpha(kGlass, 0.42f));
		StrokeRoundRect(bmp, cx, cy, cw, ch, L.S(20.0f), L.S(1.5f), WithAlpha(kIce, 0.42f));

		const float tx = cx + L.S(24.0f);
		const float ty = cy + L.S(24.0f);
		const float tw = cw - L.S(48.0f);
		const float th = tw * 9.0f / 16.0f;
		FillRoundRect(bmp, tx, ty, tw, th, L.S(14.0f), WithAlpha(kVoidTop, 0.92f));

		if (view.preview_occupied)
		{
			if (const CachedThumb* thumb = LoadSlotThumbnailCached(view.preview_thumb_path))
			{
				BlitThumbRounded(bmp, tx, ty, tw, th, L.S(14.0f), thumb->w, thumb->h, thumb->px.data());
				StrokeRoundRect(bmp, tx, ty, tw, th, L.S(14.0f), L.S(2.0f), WithAlpha(kFocus, 0.72f));
			}
			else
			{
				StrokeRoundRect(bmp, tx, ty, tw, th, L.S(14.0f), L.S(1.5f), WithAlpha(kLine, 0.8f));
				const char* ph = "Saved state (no preview yet)";
				const float phw = MeasureText(s_text_font, ph, L.S(22.0f));
				DrawText(bmp, s_text_font, ph, tx + (tw - phw) * 0.5f, ty + th * 0.5f + L.S(8.0f), L.S(22.0f), kTextDim);
			}
		}
		else
		{
			StrokeRoundRect(bmp, tx, ty, tw, th, L.S(14.0f), L.S(1.5f), WithAlpha(kLine, 0.8f));
			const char* ph = "Empty save slot";
			const float phw = MeasureText(s_text_font, ph, L.S(22.0f));
			DrawText(bmp, s_text_font, ph, tx + (tw - phw) * 0.5f, ty + th * 0.5f + L.S(8.0f), L.S(22.0f), kTextDim);
		}

		const float meta_y = ty + th + L.S(44.0f);
		DrawText(bmp, s_text_font, view.preview_title.c_str(), tx, meta_y, L.S(30.0f), kText);
		const std::string stamp = view.preview_occupied ? view.preview_timestamp : "Available for quick save";
		DrawText(bmp, s_text_font, stamp.c_str(), tx, meta_y + L.S(34.0f), L.S(20.0f), view.preview_occupied ? kIce : kTextDim);
		const char* sub = view.preview_slot == -1
			? "Auto-updated whenever you return to library"
			: (view.preview_occupied ? "Press Square to load  ·  X to overwrite  ·  Triangle to delete"
				: "Press X to save your current progress here");
		DrawText(bmp, s_text_font, FitText(s_text_font, sub, L.S(18.0f), tw).c_str(), tx, meta_y + L.S(72.0f), L.S(18.0f), kTextDim);
	}

	// The toast, then the prompts strip at the bottom.
	if (!view.toast.empty())
		DrawText(bmp, s_text_font, FitText(s_text_font, view.toast, L.S(22.0f), L.S(wide ? 1050.0f : L.content_w)).c_str(), pad,
			L.S(948.0f), L.S(22.0f), kAmber);
	const float prompts_base = L.S(1018.0f);
	if (!view.hint.empty())
	{
		DrawText(bmp, s_text_font, FitText(s_text_font, view.hint, L.S(20.0f), L.S(wide ? 1100.0f : L.content_w)).c_str(), pad,
			prompts_base, L.S(20.0f), kTextDim);
	}
	else
	{
		float px_cursor = pad;
		px_cursor += DrawText(bmp, s_icon_font, kIconCross, px_cursor, prompts_base, L.S(24.0f), kTextDim);
		px_cursor += DrawText(bmp, s_text_font, " Select", px_cursor + L.S(6.0f), prompts_base, L.S(21.0f), kTextDim) + L.S(34.0f);
		px_cursor += DrawText(bmp, s_icon_font, kIconCircle, px_cursor, prompts_base, L.S(24.0f), kTextDim);
		px_cursor += DrawText(bmp, s_text_font, " Back", px_cursor + L.S(6.0f), prompts_base, L.S(21.0f), kTextDim) + L.S(34.0f);
		if (!view.picker_hint.empty())
			DrawText(bmp, s_text_font, view.picker_hint.c_str(), px_cursor, prompts_base, L.S(21.0f), kIce);
	}

	// The destructive confirmation: an opaque plate over the panel, cancel focused first.
	if (view.dialog_open)
	{
		const float dw = L.S(600.0f);
		const float dx = L.S(28.0f);
		const float dy = L.S(430.0f);
		const float dh = L.S(300.0f);
		FillRoundRect(bmp, dx, dy, dw, dh, L.S(18.0f), WithAlpha(kVoid, 1.0f));
		StrokeRoundRect(bmp, dx, dy, dw, dh, L.S(18.0f), L.S(1.5f), kLine);
		DrawText(bmp, s_text_font, view.dialog_title.c_str(), dx + L.S(36.0f), dy + L.S(64.0f), L.S(32.0f), kText);
		// The body, word-wrapped by measure.
		std::string words = view.dialog_body;
		std::string line;
		float ly = dy + L.S(112.0f);
		size_t pos = 0;
		const float max_w = dw - L.S(72.0f);
		while (pos < words.size())
		{
			size_t end = words.find(' ', pos);
			if (end == std::string::npos)
				end = words.size();
			std::string word = words.substr(pos, end - pos);
			std::string trial = line.empty() ? word : line + " " + word;
			if (!line.empty() && MeasureText(s_text_font, trial.c_str(), L.S(21.0f)) > max_w)
			{
				DrawText(bmp, s_text_font, line.c_str(), dx + L.S(36.0f), ly, L.S(21.0f), kTextDim);
				ly += L.S(30.0f);
				line = word;
			}
			else
				line = trial;
			pos = end + 1;
		}
		if (!line.empty())
			DrawText(bmp, s_text_font, line.c_str(), dx + L.S(36.0f), ly, L.S(21.0f), kTextDim);
		// Cancel / confirm chips.
		const float chip_w = (dw - L.S(36.0f) * 2 - L.S(20.0f)) * 0.5f;
		const float chip_h = L.S(64.0f);
		const float chip_y = dy + dh - chip_h - L.S(28.0f);
		for (int i = 0; i < 2; i++)
		{
			const float cx0 = dx + L.S(36.0f) + i * (chip_w + L.S(20.0f));
			const bool focused = view.dialog_focus == i;
			const char* label = i == 0 ? view.cancel_label.c_str() : view.confirm_label.c_str();
			const uint32_t color = i == 1 ? kDanger : kText;
			if (focused)
			{
				FillRoundRect(bmp, cx0, chip_y, chip_w, chip_h, L.S(12.0f), WithAlpha(kFocus, 0.28f));
				StrokeRoundRect(bmp, cx0, chip_y, chip_w, chip_h, L.S(12.0f), L.S(2.0f), WithAlpha(kFocus, 0.9f));
			}
			else
			{
				FillRoundRect(bmp, cx0, chip_y, chip_w, chip_h, L.S(12.0f), WithAlpha(kGlass, 0.35f));
			}
			const float tw = MeasureText(s_text_font, label, L.S(24.0f));
			DrawText(bmp, s_text_font, label, cx0 + (chip_w - tw) * 0.5f, chip_y + L.S(41.0f), L.S(24.0f), color);
		}
	}
}

Bitmap s_panel;
uint64_t s_composed_revision = 0;
int s_composed_height = 0;
GSTexture* s_panel_tex = nullptr;
GSTexture* s_dim_tex = nullptr;
GSDevice* s_tex_dev = nullptr;
bool s_upload_dirty = false;
uint64_t s_pixels_revision = 0; // changes with every recomposition (OrbisPauseMenuPanelPixels)

uint32_t DimColor()
{
	return RgbA(0x01020A, 0.55f); // the void's black, over half strength
}

// Recomposes the panel for a display `height` pixels tall when the published view changed. True when
// it did.
bool ComposeIfChanged(int height)
{
	caliza::PauseMenuView view;
	{
		std::lock_guard<std::mutex> lock(s_state_mtx);
		view = s_view;
	}
	if (view.revision == s_composed_revision && height == s_composed_height)
		return false;
	ComposePanel(s_panel, view, height);
	s_composed_revision = view.revision;
	s_composed_height = height;
	s_pixels_revision++;
	return true;
}
} // namespace

// Outside the swapchain's render pass (OrbisPreparePanels' place, and PresentCurrentFrame's start):
// the composition and the texture uploads. Draw-only inside the pass.
void OrbisPauseMenuPrepare()
{
	if (!s_view_visible.load(std::memory_order_acquire))
		return;
	if (!g_gs_device)
		return;

	const int height = g_gs_device->GetWindowHeight();
	if (height <= 0)
		return;
	if (ComposeIfChanged(height))
		s_upload_dirty = true;

	if (s_tex_dev != g_gs_device.get())
	{
		// The textures went with the old device.
		s_panel_tex = nullptr;
		s_dim_tex = nullptr;
		s_tex_dev = g_gs_device.get();
		s_upload_dirty = true;
	}
	if (!s_dim_tex)
	{
		s_dim_tex = s_tex_dev->CreateTexture(1, 1, 1, GSTexture::Format::Color);
		if (s_dim_tex)
		{
			const uint32_t black = DimColor();
			s_dim_tex->Update(GSVector4i(0, 0, 1, 1), &black, 4);
		}
	}
	if (s_upload_dirty && s_panel.w > 0 && s_panel.h > 0)
	{
		if (s_panel_tex && (s_panel_tex->GetWidth() != s_panel.w || s_panel_tex->GetHeight() != s_panel.h))
		{
			s_tex_dev->Recycle(s_panel_tex);
			s_panel_tex = nullptr;
		}
		if (!s_panel_tex)
			s_panel_tex = s_tex_dev->CreateTexture(s_panel.w, s_panel.h, 1, GSTexture::Format::Color);
		if (s_panel_tex)
		{
			s_panel_tex->Update(GSVector4i(0, 0, s_panel.w, s_panel.h), s_panel.px.data(),
				static_cast<u32>(s_panel.w) * 4);
			s_upload_dirty = false;
		}
	}
}

void OrbisPauseMenuDraw()
{
	if (!s_view_visible.load(std::memory_order_acquire) || !g_gs_device || s_tex_dev != g_gs_device.get())
		return;
	const float ww = static_cast<float>(g_gs_device->GetWindowWidth());
	const float wh = static_cast<float>(g_gs_device->GetWindowHeight());
	// The dim first (the game stays readable under it), then the panel at the left edge.
	if (s_dim_tex)
		OrbisVkPresentBlend(s_dim_tex, GSVector4(0.0f, 0.0f, 1.0f, 1.0f), GSVector4(0.0f, 0.0f, ww, wh));
	if (s_panel_tex)
	{
		const float pw = static_cast<float>(s_panel_tex->GetWidth());
		const float ph = static_cast<float>(s_panel_tex->GetHeight());
		OrbisVkPresentBlend(s_panel_tex, GSVector4(0.0f, 0.0f, 1.0f, 1.0f), GSVector4(0.0f, 0.0f, pw, ph));
	}
}

bool OrbisPauseMenuPanelPixels(int height, const uint32_t** px, int* w, int* h, uint32_t* dim, uint64_t* revision)
{
	if (!s_view_visible.load(std::memory_order_acquire) || height <= 0)
		return false;
	ComposeIfChanged(height);
	if (s_panel.w <= 0 || s_panel.h <= 0)
		return false;
	*px = s_panel.px.data();
	*w = s_panel.w;
	*h = s_panel.h;
	*dim = DimColor();
	*revision = s_pixels_revision;
	return true;
}

#else // !ORBIS_VULKAN

void OrbisPauseMenuPrepare()
{
}

void OrbisPauseMenuDraw()
{
}

bool OrbisPauseMenuPanelPixels(int, const uint32_t**, int*, int*, uint32_t*, uint64_t*)
{
	return false;
}

#endif
