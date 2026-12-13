// Caliza in-game graphics auto-tuner (launched from the in-game pause menu).
// Never modifies aesthetic display filters (CRT/TVShader). Tunes real quality and speed settings:
// resolution, GPU readbacks (if 1x is readback-limited), anisotropic filtering (8x, hardware
// renderer only), FXAA (hardware renderer only), clean deinterlacing (Auto) and VSync.
// Hardware renderer: 1x, then 2x, 3x. paraLLEl-GS ignores MaxAnisotropy and fxaa, so those
// candidates are not measured there. Its ladder is 1x, explicit X2, then 2x (which is X4 when
// pgsSuperSampling is 0). X8/X16 stay manual. X2 writes EmuCore/GS/pgsSuperSampling=1 with
// upscale_multiplier=1. 1x and 2x write pgsSuperSampling=0 so an explicit X2 cannot stick.
// Trials live in the CPU thread's memory settings layer. The only disk edit
// is the final validated winner; a crash or cancellation cannot strand a trial.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include "pcsx2/Config.h"
#include "pcsx2/VMManager.h"
#include "common/SettingsInterface.h"
#include "ps4/include/CalizaTune.h"
#include "ps5/frontend/fe_settings.h"

// Tuner status lines for the GS overlay box (GSRenderer.cpp picks them up while active).
std::atomic<int> g_orbis_tune_active{0};
static std::mutex s_status_mutex;
static char s_line1[64] = {};
static char s_line2[64] = {};

void OrbisSmartTuneStatus(char* first, char* second, size_t size)
{
	std::lock_guard<std::mutex> lock(s_status_mutex);
	std::snprintf(first, size, "%s", s_line1);
	std::snprintf(second, size, "%s", s_line2);
}

extern const char* OrbisGameIniPath();
extern std::atomic<int> g_orbis_gsini_reload;
extern bool g_orbis_pgs;
extern "C" uint64_t ps4_probe_frames();
extern "C" uint32_t ps4_probe_elf_crc();

namespace
{
std::atomic<bool> g_tune_running{false};
std::atomic<bool> g_tune_cancel{false};
std::mutex g_tune_thread_mtx;
std::thread g_tune_thread;

std::atomic<bool> s_armed{false};
std::atomic<float> s_guest_hz{0};
uint32_t s_elf_crc = 0;
std::string s_disc_serial;
bool s_allow_fast_readbacks = false;

void TuneStatus(const char* line1, const char* line2)
{
	std::lock_guard<std::mutex> lock(s_status_mutex);
	snprintf(s_line2, sizeof(s_line2), "%s", line2 ? line2 : "");
	snprintf(s_line1, sizeof(s_line1), "%s", line1 ? line1 : "");
	g_orbis_tune_active.store(line1 ? 1 : 0, std::memory_order_release);
}

void TuneStatusOff()
{
	g_orbis_tune_active.store(0, std::memory_order_release);
}

bool SleepCancelableMs(int total_ms)
{
	for (int elapsed = 0; elapsed < total_ms; elapsed += 100)
	{
		if (g_tune_cancel.load(std::memory_order_acquire))
			return false;
		usleep(1000 * std::min(100, total_ms - elapsed));
	}
	return !g_tune_cancel.load(std::memory_order_acquire);
}

using MeasureResult = CalizaTune::Window;
MeasureResult Measure()
{
	MeasureResult r;
	auto start = std::chrono::steady_clock::now();
	uint64_t frames = ps4_probe_frames();
	for (unsigned i = 0; i < MeasureResult::Samples; ++i)
	{
		if (!SleepCancelableMs(250))
			break;
		const auto now = std::chrono::steady_clock::now();
		const uint64_t next = ps4_probe_frames();
		const double seconds = std::chrono::duration<double>(now - start).count();
		const float hz = s_guest_hz.load();
		if (ps4_probe_elf_crc() != s_elf_crc || !r.Add(next - frames, seconds, hz))
		{
			printf("[smarttune] discarded sample: %llu frames in %.3fs at %.2f Hz, ELF %08X (expected %08X)\n",
				static_cast<unsigned long long>(next - frames), seconds, hz, ps4_probe_elf_crc(), s_elf_crc);
			g_tune_cancel.store(true, std::memory_order_release);
			break;
		}
		frames = next;
		start = now;
	}
	return r;
}

// Hardware rungs are internal resolution. paraLLEl-GS rungs are super sampling:
// X2 is explicit (pgsSuperSampling=1, multiplier stays 1). 2x with pgsSuperSampling=0
// is X4, because effective_super_sampling_setting derives 2x -> X4, 3x -> X8, 4x -> X16.
// The unattended PGS ladder stops at that X4.
struct ResRung
{
	float upscale;
	int pgs_ss;
	const char* tag;
	const char* osd;
};

struct Candidate
{
	float upscale = 1.0f;
	int readbacks = 0;   // HWDownloadMode: 0 Accurate, 3 Don't wait
	int ee_rate = 0;     // EmuCore/Speedhacks/EECycleRate: 0=100%, -1=75%
	int ee_skip = 0;     // EmuCore/Speedhacks/EECycleSkip: 0=Off, 1=Mild
	int aniso = 0;       // MaxAnisotropy (hardware renderer only; paraLLEl-GS never reads it)
	bool fxaa = false;   // hardware renderer only; paraLLEl-GS never reads it
	int deinterlace = 0; // GSInterlaceMode::Automatic
	bool vsync = true;
	// EmuCore/GS/pgsSuperSampling. 0 derives from upscale_multiplier (1x -> off, 2x -> X4).
	// 1 is explicit X2 and wins over the multiplier, so 1x and 2x must write 0 or X2 sticks.
	int pgs_ss = 0;
};

using Change = fe::settings::Change;
std::vector<Change> CandidateChanges(const Candidate& c)
{
	std::vector<Change> changes = {
		{Change::Set, "upscale_multiplier", std::to_string(static_cast<int>(c.upscale))},
		{Change::Set, "EmuCore/Speedhacks/EECycleRate", std::to_string(c.ee_rate)},
		{Change::Set, "EmuCore/Speedhacks/EECycleSkip", std::to_string(c.ee_skip)},
		{Change::Set, "deinterlace_mode", std::to_string(c.deinterlace)},
		{Change::Set, "VsyncEnable", c.vsync ? "true" : "false"},
	};
	if (g_orbis_pgs)
		changes.push_back({Change::Set, "pgsSuperSampling", std::to_string(c.pgs_ss)});
	else
	{
		if (s_allow_fast_readbacks)
			changes.push_back({Change::Set, "HWDownloadMode", std::to_string(c.readbacks)});
		changes.push_back({Change::Set, "MaxAnisotropy", std::to_string(c.aniso)});
		changes.push_back({Change::Set, "fxaa", c.fxaa ? "true" : "false"});
	}
	return changes;
}

// The worker never reads mutable GS/CPU configuration. The CPU thread merges
// a generation into its normal reload and acknowledges the effective settings.
std::mutex s_trial_mutex;
Candidate s_trial;
bool s_trial_active = false;
unsigned s_generation = 0;
std::atomic<unsigned> s_applied{0};

void ClearTrial()
{
	std::lock_guard<std::mutex> lock(s_trial_mutex);
	if (!s_trial_active)
		return;
	s_trial_active = false;
	g_orbis_gsini_reload.store(1, std::memory_order_release);
}

bool ApplyTrial(const Candidate& c)
{
	unsigned generation;
	{
		std::lock_guard<std::mutex> lock(s_trial_mutex);
		if (g_tune_cancel.load(std::memory_order_acquire))
			return false;
		generation = ++s_generation;
		s_trial = c;
		s_trial_active = true;
	}
	g_orbis_gsini_reload.store(1, std::memory_order_release);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
	while (std::chrono::steady_clock::now() < deadline)
	{
		if (g_tune_cancel.load(std::memory_order_acquire))
			return false;
		if (s_applied.load(std::memory_order_acquire) == generation)
		{
			const uint64_t frames = ps4_probe_frames();
			if (SleepCancelableMs(1200) && ps4_probe_elf_crc() == s_elf_crc && ps4_probe_frames() > frames)
				return true;
			break;
		}
		usleep(50000);
	}
	g_tune_cancel.store(true, std::memory_order_release);
	return false;
}

void TuneThread(int lead_in_seconds)
{
	struct Guard
	{
		~Guard()
		{
			ClearTrial();
			g_tune_running.store(false, std::memory_order_release);
		}
	} guard;

	const char* ini = OrbisGameIniPath();
	if (!ini || !*ini)
	{
		printf("[smarttune] no game settings file for this game; tuning impossible\n");
		TuneStatusOff();
		return;
	}
	std::string original;
	const bool existed = fe::settings::ReadFile(ini, original);
	if (!existed && fe::settings::Exists(ini))
	{
		printf("[smarttune] cannot read game settings; not tuning\n");
		return;
	}

	auto restore_original = [&](const char* l1, const char* l2) {
		ClearTrial();
		TuneStatus(l1, l2);
		SleepCancelableMs(4000);
		TuneStatusOff();
	};

	char line1[64], line2[64];
	for (int left = lead_in_seconds; left > 0; left--)
	{
		snprintf(line1, sizeof(line1), "AUTO-TUNE IN %ds", left);
		TuneStatus(line1, "KEEP PLAYING NORMALLY");
		if (!SleepCancelableMs(1000))
		{
			restore_original("AUTO-TUNE CANCELLED", "SETTINGS RESTORED");
			return;
		}
	}

	Candidate best;

	// Step 1: 1x baseline with clean deinterlace + VSync (never touches TVShader/CRT).
	TuneStatus("TUNE: 1x BASELINE", "MEASURING - PLAY!");
	if (!ApplyTrial(best))
	{
		restore_original(g_tune_cancel.load() ? "AUTO-TUNE CANCELLED" : "TUNE FAILED", "SETTINGS RESTORED");
		return;
	}
	MeasureResult base_m = Measure();
	printf("[smarttune] 1x accurate: avg %.1f%%, dips %d -> %s\n", base_m.avg, base_m.dips, base_m.Passes() ? "pass" : "fail");
	fflush(stdout);
	if (g_tune_cancel.load(std::memory_order_acquire))
	{
		restore_original("AUTO-TUNE CANCELLED", "SETTINGS RESTORED");
		return;
	}

	bool baseline_passed = base_m.Passes();
	if (!baseline_passed && !g_orbis_pgs && s_allow_fast_readbacks)
	{
		// Test whether GPU readbacks (Don't wait) recover full speed at 1x.
		// Hardware renderer only: paraLLEl-GS never reads GSConfig.HWDownloadMode.
		Candidate fast_rb = best;
		fast_rb.readbacks = 3;
		TuneStatus("TUNE: FAST READBACKS", "MEASURING 1x - PLAY!");
		if (ApplyTrial(fast_rb))
		{
			MeasureResult rb_m = Measure();
			printf("[smarttune] 1x fast readbacks: avg %.1f%%, dips %d -> %s\n", rb_m.avg, rb_m.dips, rb_m.Passes() ? "pass" : "fail");
			fflush(stdout);
			if (rb_m.Passes())
			{
				best = fast_rb;
				baseline_passed = true;
			}
		}
		if (g_tune_cancel.load(std::memory_order_acquire))
		{
			restore_original("AUTO-TUNE CANCELLED", "SETTINGS RESTORED");
			return;
		}
	}

	// If still CPU-bound at 1x (e.g. Burnout 3 on base PS4 Jaguar), test EE 75% then EE 75% + Mild Cycle Skip.
	if (!baseline_passed)
	{
		const struct { int rate, skip; const char* label; } cpu_trials[] = {
			{-1, 0, "CPU FAST (75%)"},
			{-1, 1, "CPU TURBO (75%+SKIP)"},
		};
		for (const auto& ct : cpu_trials)
		{
			Candidate trial = best;
			trial.ee_rate = ct.rate;
			trial.ee_skip = ct.skip;
			snprintf(line1, sizeof(line1), "TUNE: %s", ct.label);
			TuneStatus(line1, "MEASURING 1x - PLAY!");
			if (ApplyTrial(trial))
			{
				MeasureResult cm = Measure();
				printf("[smarttune] %s: avg %.1f%%, dips %d -> %s\n", ct.label, cm.avg, cm.dips, cm.Passes() ? "pass" : "fail");
				fflush(stdout);
				if (cm.Passes())
				{
					best = trial;
					baseline_passed = true;
				}
			}
			if (g_tune_cancel.load(std::memory_order_acquire))
			{
				restore_original("AUTO-TUNE CANCELLED", "SETTINGS RESTORED");
				return;
			}
			if (baseline_passed)
				break;
		}
	}

	if (!baseline_passed)
	{
		printf("[smarttune] baseline 1x fails; no passing candidate, leaving settings unchanged\n");
		restore_original("TUNE: CPU LIMITED", "1x ISN'T FULL SPEED");
		return;
	}

	// Step 2: Resolution ladder, pruning at the first failure.
	// Each PGS rung writes pgsSuperSampling, so falling back from X2 to 1x or 2x cannot leave X2 set.
	static const ResRung ladder_hw[] = {
		{2.0f, 0, "2x", "TUNE: 2x RESOLUTION"},
		{3.0f, 0, "3x", "TUNE: 3x RESOLUTION"},
	};
	static const ResRung ladder_pgs[] = {
		{1.0f, 1, "X2", "TUNE: X2 SSAA"},
		{2.0f, 0, "2x", "TUNE: 2x (X4)"},
	};
	for (const ResRung& rung : (g_orbis_pgs ? ladder_pgs : ladder_hw))
	{
		Candidate trial = best;
		trial.upscale = rung.upscale;
		trial.pgs_ss = rung.pgs_ss;
		TuneStatus(rung.osd, "MEASURING - PLAY!");
		if (!ApplyTrial(trial))
		{
			if (g_tune_cancel.load(std::memory_order_acquire))
			{
				restore_original("AUTO-TUNE CANCELLED", "SETTINGS RESTORED");
				return;
			}
			break;
		}
		MeasureResult m = Measure();
		printf("[smarttune] %s: avg %.1f%%, dips %d -> %s\n", rung.tag, m.avg, m.dips, m.Passes() ? "pass" : "fail");
		fflush(stdout);
		if (g_tune_cancel.load(std::memory_order_acquire))
		{
			restore_original("AUTO-TUNE CANCELLED", "SETTINGS RESTORED");
			return;
		}
		if (m.Passes())
			best = trial;
		else
			break;
	}

	// Steps 3-4 are hardware-renderer only. paraLLEl-GS never reads MaxAnisotropy or fxaa,
	// so measuring 1x+AF8 / 1x+FXAA there is noise (a failed AF8 and a passed FXAA can be
	// the same picture).
	if (!g_orbis_pgs)
	{
		// Step 3: Anisotropic 8x at winning resolution.
		{
			Candidate trial = best;
			trial.aniso = 8;
			snprintf(line1, sizeof(line1), "TUNE: %gx + ANISO 8x", static_cast<double>(best.upscale));
			TuneStatus(line1, "MEASURING - PLAY!");
			if (ApplyTrial(trial))
			{
				MeasureResult m = Measure();
				printf("[smarttune] %gx+AF8: avg %.1f%%, dips %d -> %s\n", static_cast<double>(best.upscale), m.avg, m.dips,
					m.Passes() ? "pass" : "fail");
				fflush(stdout);
				if (m.Passes())
					best = trial;
			}
			if (g_tune_cancel.load(std::memory_order_acquire))
			{
				restore_original("AUTO-TUNE CANCELLED", "SETTINGS RESTORED");
				return;
			}
		}

		// Step 4: FXAA anti-aliasing at winning resolution.
		{
			Candidate trial = best;
			trial.fxaa = true;
			snprintf(line1, sizeof(line1), "TUNE: %gx + FXAA", static_cast<double>(best.upscale));
			TuneStatus(line1, "MEASURING - PLAY!");
			if (ApplyTrial(trial))
			{
				MeasureResult m = Measure();
				printf("[smarttune] %gx+FXAA: avg %.1f%%, dips %d -> %s\n", static_cast<double>(best.upscale), m.avg, m.dips,
					m.Passes() ? "pass" : "fail");
				fflush(stdout);
				if (m.Passes())
					best = trial;
			}
			if (g_tune_cancel.load(std::memory_order_acquire))
			{
				restore_original("AUTO-TUNE CANCELLED", "SETTINGS RESTORED");
				return;
			}
		}
	}

	// Recheck the winner after the ladder: a menu-to-gameplay transition
	// can invalidate a passing sample. Never overwrite a concurrent user edit.
	TuneStatus("TUNE: FINAL CHECK", "KEEP PLAYING NORMALLY");
	if (!ApplyTrial(best) || !Measure().Passes())
	{
		restore_original("TUNE: NO STABLE RESULT", "SETTINGS UNCHANGED");
		return;
	}
	bool saved = false;
	{
		std::lock_guard<std::recursive_mutex> lock(fe::settings::MutationMutex());
		std::string current, summary, error;
		const bool present = fe::settings::ReadFile(ini, current);
		if (existed == present && (present || !fe::settings::Exists(ini)) && current == original &&
			!g_tune_cancel.load(std::memory_order_acquire) && ps4_probe_elf_crc() == s_elf_crc)
			saved = fe::settings::EditSettingsFile(ini, "# Caliza game settings", CandidateChanges(best), summary, error);
		if (!saved)
			printf("[smarttune] cannot persist winner: %s\n", error.empty() ? "settings or game changed" : error.c_str());
	}
	ClearTrial();
	if (!saved)
	{
		restore_original("TUNE NOT SAVED", "SETTINGS UNCHANGED");
		return;
	}
	char res[32];
	if (best.pgs_ss == 1)
		snprintf(res, sizeof(res), "X2");
	else if (g_orbis_pgs && best.upscale >= 1.5f)
		snprintf(res, sizeof(res), "2x (X4)");
	else
		snprintf(res, sizeof(res), "%gx", static_cast<double>(best.upscale));
	snprintf(line1, sizeof(line1), "SAVED: %s%s%s", res,
		best.aniso ? " + AF8" : "", best.fxaa ? " + FXAA" : "");
	snprintf(line2, sizeof(line2), "VSYNC + AUTO DEINTERLACE%s", best.readbacks == 3 ? " + FAST RB" : "");
	TuneStatus(line1, line2);
	printf("[smarttune] winner: upscale=%gx pgsSuperSampling=%d readbacks=%d aniso=%d fxaa=%d deinterlace=%d vsync=%d\n",
		static_cast<double>(best.upscale), best.pgs_ss, best.readbacks, best.aniso, best.fxaa ? 1 : 0, best.deinterlace,
		best.vsync ? 1 : 0);
	fflush(stdout);
	SleepCancelableMs(6000);
	TuneStatusOff();
}

void StartTuneThread(bool allow_fast_readbacks)
{
	bool expected = false;
	if (!g_tune_running.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
		return;
	g_tune_cancel.store(false, std::memory_order_release);
	std::lock_guard<std::mutex> lock(g_tune_thread_mtx);
	if (g_tune_thread.joinable())
		g_tune_thread.join();
	s_elf_crc = VMManager::GetCurrentCRC();
	s_disc_serial = VMManager::GetDiscSerial();
	s_allow_fast_readbacks = allow_fast_readbacks && !s_disc_serial.empty() &&
		!CalizaTune::NeedsAccurateReadbacks(s_disc_serial);
	g_tune_thread = std::thread([] { TuneThread(3); });
}
} // namespace

// CPU thread only. A shelf launch arms the tuner before renderer and VM
// initialization. Wait for the first real ELF instead of timing the BIOS.
void OrbisSmartTuneTickCpu(bool safe_video, bool allow_fast_readbacks)
{
	if (!s_armed.load(std::memory_order_relaxed) && !g_tune_running.load(std::memory_order_acquire))
		return;
	const bool executing = VMManager::Internal::HasBootedELF() && VMManager::GetState() == VMState::Running;
	const bool nominal = VMManager::GetLimiterMode() == LimiterModeType::Nominal &&
		std::abs(VMManager::GetTargetSpeed() - 1.0f) <= 0.05f;
	s_guest_hz.store(VMManager::GetFrameRate(), std::memory_order_relaxed);
	if (s_armed.load(std::memory_order_acquire))
	{
		if (!executing || !nominal)
			return;
		s_armed.store(false, std::memory_order_release);
		if (safe_video || EmuConfig.GS.Renderer == GSRendererType::SW)
		{
			printf("[smarttune] disabled during safe video or software rendering\n");
			return;
		}
		StartTuneThread(allow_fast_readbacks);
	}
	else if (!executing || !nominal || VMManager::GetCurrentCRC() != s_elf_crc || VMManager::GetDiscSerial() != s_disc_serial)
		g_tune_cancel.store(true, std::memory_order_release);
}

unsigned OrbisSmartTuneOverlayCpu(SettingsInterface& si)
{
	std::lock_guard<std::mutex> lock(s_trial_mutex);
	if (!s_trial_active || g_tune_cancel.load(std::memory_order_acquire))
		return 0;
	for (const Change& change : CandidateChanges(s_trial))
	{
		const size_t slash = change.key.rfind('/');
		const std::string section = slash == std::string::npos ? "EmuCore/GS" : change.key.substr(0, slash);
		si.SetStringValue(section.c_str(), change.key.substr(slash + 1).c_str(), change.value.c_str());
	}
	si.SetBoolValue("Caliza", "AutoPerfAssist", false);
	return s_generation;
}

void OrbisSmartTuneAppliedCpu(unsigned generation)
{
	if (!generation)
		return;
	std::lock_guard<std::mutex> lock(s_trial_mutex);
	if (!s_trial_active || s_generation != generation)
		return;
	const auto& gs = EmuConfig.GS;
	const Candidate& c = s_trial;
	const bool renderer_matches = g_orbis_pgs ? static_cast<int>(gs.PGSSuperSampling) == c.pgs_ss :
		((!s_allow_fast_readbacks || static_cast<int>(gs.HWDownloadMode) == c.readbacks) &&
			static_cast<int>(gs.MaxAnisotropy) == c.aniso && gs.FXAA == c.fxaa);
	if (renderer_matches && gs.UpscaleMultiplier == c.upscale && gs.VsyncEnable == c.vsync &&
		static_cast<int>(EmuConfig.Speedhacks.EECycleRate) == c.ee_rate &&
		static_cast<int>(EmuConfig.Speedhacks.EECycleSkip) == c.ee_skip)
		s_applied.store(generation, std::memory_order_release);
	else
		g_tune_cancel.store(true, std::memory_order_release);
}

bool OrbisSmartTuneIsRunning()
{
	return s_armed.load(std::memory_order_acquire) || g_tune_running.load(std::memory_order_acquire);
}

void OrbisSmartTuneCancel()
{
	s_armed.store(false, std::memory_order_release);
	if (g_tune_running.load(std::memory_order_acquire))
		g_tune_cancel.store(true, std::memory_order_release);
}

bool OrbisSmartTuneCancelAndWait(int timeout_ms)
{
	OrbisSmartTuneCancel();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
	while (g_tune_running.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
		usleep(20000);
	const bool running = g_tune_running.load(std::memory_order_acquire);
	if (!running)
	{
		std::lock_guard<std::mutex> lock(g_tune_thread_mtx);
		if (g_tune_thread.joinable())
			g_tune_thread.join();
	}
	return !running;
}

void OrbisSmartTuneStartFromMenu()
{
	s_armed.store(true, std::memory_order_release);
}

// Legacy boot-flag entry point kept for compatibility.
void OrbisSmartTuneStart()
{
	OrbisSmartTuneStartFromMenu();
}
