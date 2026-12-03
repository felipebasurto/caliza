// Caliza in-game graphics auto-tuner (launched from the in-game pause menu).
// Never modifies aesthetic display filters (CRT/TVShader). Tunes real quality and speed settings:
// resolution, GPU readbacks (if 1x is readback-limited), anisotropic filtering (8x, hardware
// renderer only), FXAA (hardware renderer only), clean deinterlacing (Auto) and VSync.
// Hardware renderer: 1x, then 2x, 3x. paraLLEl-GS ignores MaxAnisotropy and fxaa, so those
// candidates are not measured there. Its ladder is 1x, explicit X2, then 2x (which is X4 when
// pgsSuperSampling is 0). X8/X16 stay manual. X2 writes EmuCore/GS/pgsSuperSampling=1 with
// upscale_multiplier=1. 1x and 2x write pgsSuperSampling=0 so an explicit X2 cannot stick.
// Measure and settle lengths are unchanged: nothing tests them, and the noisy 1x+AF8/FXAA
// results came from settings this renderer does not read.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "pcsx2/Config.h"
#include "pcsx2/GS/GSExtra.h"
#include "pcsx2/PerformanceMetrics.h"

// Tuner status lines for the GS overlay box (GSRenderer.cpp picks them up while active).
std::atomic<int> g_orbis_tune_active{0};
char g_orbis_tune_line1[64] = {};
char g_orbis_tune_line2[64] = {};

extern const char* OrbisGameIniPath();
extern void OrbisOSDLabel(const char* text);
extern std::atomic<int> g_orbis_gsini_reload;
extern bool g_orbis_pgs;

namespace
{
std::atomic<bool> g_tune_running{false};
std::atomic<bool> g_tune_cancel{false};
std::mutex g_tune_thread_mtx;
std::thread g_tune_thread;

constexpr float kPassAvgSpeed = 98.0f;
constexpr float kDipSpeed = 94.0f;
constexpr int kMaxDips = 3;
constexpr int kMeasureSeconds = 5;
constexpr int kMeasureHz = 4;

std::string ReadFile(const char* path)
{
	FILE* f = std::fopen(path, "r");
	if (!f)
		return {};
	std::string out;
	char buf[512];
	while (size_t n = std::fread(buf, 1, sizeof(buf), f))
		out.append(buf, n);
	std::fclose(f);
	return out;
}

bool WriteRaw(const char* path, const std::string& out)
{
	const std::string tmp = std::string(path) + ".smarttune.tmp";
	FILE* f = std::fopen(tmp.c_str(), "w");
	if (!f)
	{
		const std::string parent(path);
		const size_t slash = parent.rfind('/');
		if (slash != std::string::npos && slash > 0)
		{
			mkdir(parent.substr(0, slash).c_str(), 0777);
			f = std::fopen(tmp.c_str(), "w");
		}
	}
	if (!f)
		return false;
	const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size() && std::fflush(f) == 0;
	std::fclose(f);
	if (!ok)
	{
		std::remove(tmp.c_str());
		return false;
	}
	return std::rename(tmp.c_str(), path) == 0;
}

std::string TrimIniToken(std::string token)
{
	while (!token.empty() && (token.back() == ' ' || token.back() == '\t' || token.back() == '\r'))
		token.pop_back();
	size_t begin = 0;
	while (begin < token.size() && (token[begin] == ' ' || token[begin] == '\t'))
		begin++;
	return token.substr(begin);
}

bool WriteIniKeyMap(const char* path, const std::string& original,
	const std::vector<std::pair<std::string, std::string>>& updates, const std::vector<std::string>& removals = {})
{
	auto canonical_line_key = [](const std::string& raw) {
		if (raw.find('/') != std::string::npos)
			return raw;
		return std::string("EmuCore/GS/") + raw;
	};
	std::vector<bool> written(updates.size(), false);
	std::string out;
	out.reserve(original.size() + 256);
	size_t pos = 0;
	while (pos < original.size())
	{
		size_t eol = original.find('\n', pos);
		if (eol == std::string::npos)
			eol = original.size();
		const std::string line = original.substr(pos, eol - pos);
		int matched = -1;
		bool removed = false;
		const size_t eq = line.find('=');
		if (eq != std::string::npos)
		{
			const std::string key = TrimIniToken(line.substr(0, eq));
			std::string stripped = key;
			if (stripped.compare(0, 11, "EmuCore/GS/") == 0)
				stripped.erase(0, 11);
			auto key_matches = [&](const std::string& target) {
				return key == target || stripped == target || key == canonical_line_key(target);
			};
			for (const std::string& target : removals)
				if (key_matches(target))
				{
					removed = true;
					break;
				}
			if (!removed)
				for (size_t i = 0; i < updates.size(); ++i)
				{
					if (key_matches(updates[i].first))
					{
						matched = static_cast<int>(i);
						break;
					}
				}
		}
		if (!removed)
		{
			if (matched >= 0)
			{
				if (!written[static_cast<size_t>(matched)])
				{
					out += canonical_line_key(updates[static_cast<size_t>(matched)].first) + " = " +
						updates[static_cast<size_t>(matched)].second + "\n";
					written[static_cast<size_t>(matched)] = true;
				}
			}
			else
			{
				out += line;
				out += '\n';
			}
		}
		pos = eol + 1;
	}
	for (size_t i = 0; i < updates.size(); ++i)
		if (!written[i])
			out += canonical_line_key(updates[i].first) + " = " + updates[i].second + "\n";
	return WriteRaw(path, out);
}

std::optional<std::string> ReadIniValue(const std::string& text, const std::string& wanted_key)
{
	size_t pos = 0;
	while (pos < text.size())
	{
		size_t eol = text.find('\n', pos);
		if (eol == std::string::npos)
			eol = text.size();
		const std::string line = text.substr(pos, eol - pos);
		const size_t eq = line.find('=');
		if (eq != std::string::npos && TrimIniToken(line.substr(0, eq)) == wanted_key)
			return TrimIniToken(line.substr(eq + 1));
		pos = eol + 1;
	}
	return std::nullopt;
}

void TuneStatus(const char* line1, const char* line2)
{
	snprintf(g_orbis_tune_line2, sizeof(g_orbis_tune_line2), "%s", line2 ? line2 : "");
	snprintf(g_orbis_tune_line1, sizeof(g_orbis_tune_line1), "%s", line1 ? line1 : "");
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
		usleep(100000);
	}
	return !g_tune_cancel.load(std::memory_order_acquire);
}

struct MeasureResult
{
	float avg = 0.0f;
	int dips = 0;
	bool Passes() const { return avg >= kPassAvgSpeed && dips <= kMaxDips; }
};

MeasureResult Measure(int seconds)
{
	MeasureResult r;
	const int samples = seconds * kMeasureHz;
	float sum = 0.0f;
	int got = 0;
	for (int i = 0; i < samples; i++)
	{
		if (!SleepCancelableMs(1000 / kMeasureHz))
			break;
		const float speed = PerformanceMetrics::GetSpeed();
		if (speed <= 0.0f)
			continue;
		sum += speed;
		if (speed < kDipSpeed)
			r.dips++;
		got++;
	}
	r.avg = got ? sum / got : 0.0f;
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

class AutoPerfAssistGuard
{
public:
	AutoPerfAssistGuard(const char* path, const std::string& original)
		: m_path(path), m_original_value(ReadIniValue(original, kKey))
	{
	}
	~AutoPerfAssistGuard() { Restore(); }

	void MarkOverridden() { m_active = true; }

private:
	static constexpr const char* kKey = "Caliza/AutoPerfAssist";

	void Restore()
	{
		if (!m_active)
			return;
		m_active = false;
		const std::string cur = ReadFile(m_path.c_str());
		const std::optional<std::string> current = ReadIniValue(cur, kKey);
		bool changed = false;
		if (m_original_value.has_value())
		{
			if (!current.has_value() || *current != *m_original_value)
				changed = WriteIniKeyMap(m_path.c_str(), cur, {{kKey, *m_original_value}});
		}
		else if (current.has_value())
		{
			changed = WriteIniKeyMap(m_path.c_str(), cur, {}, {kKey});
		}
		if (changed)
			g_orbis_gsini_reload.store(1, std::memory_order_release);
	}

	std::string m_path;
	std::optional<std::string> m_original_value;
	bool m_active = false;
};

bool WaitApplied(const Candidate& c)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
	while (std::chrono::steady_clock::now() < deadline)
	{
		if (g_tune_cancel.load(std::memory_order_acquire))
			return false;
		// pgsSuperSampling is live on paraLLEl-GS (GSRendererPGS::UpdateConfig). The hardware
		// renderer does not consume it, and this tuner only writes the key while PGS is active.
		const bool pgs_ss_ok = !g_orbis_pgs || static_cast<int>(GSConfig.PGSSuperSampling) == c.pgs_ss;
		if (GSConfig.UpscaleMultiplier == c.upscale &&
			static_cast<int>(GSConfig.HWDownloadMode) == c.readbacks &&
			static_cast<int>(EmuConfig.Speedhacks.EECycleRate) == c.ee_rate &&
			static_cast<int>(EmuConfig.Speedhacks.EECycleSkip) == c.ee_skip &&
			static_cast<int>(GSConfig.MaxAnisotropy) == c.aniso &&
			GSConfig.FXAA == c.fxaa &&
			static_cast<int>(GSConfig.InterlaceMode) == c.deinterlace &&
			GSConfig.VsyncEnable == c.vsync &&
			pgs_ss_ok)
		{
			return SleepCancelableMs(1200);
		}
		usleep(150000);
	}
	return false;
}

void TuneThread(int lead_in_seconds)
{
	struct Guard
	{
		~Guard()
		{
			g_tune_running.store(false, std::memory_order_release);
			g_tune_cancel.store(false, std::memory_order_release);
		}
	} guard;

	const char* ini = OrbisGameIniPath();
	if (!ini || !*ini)
	{
		printf("[smarttune] no game settings file for this game; tuning impossible\n");
		TuneStatusOff();
		return;
	}
	const std::string original = ReadFile(ini);
	AutoPerfAssistGuard auto_perf_guard(ini, original);

	auto restore_original = [&](const char* l1, const char* l2) {
		WriteRaw(ini, original);
		g_orbis_gsini_reload.store(1, std::memory_order_release);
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

	auto apply = [&](const Candidate& c) -> bool {
		char up[16];
		snprintf(up, sizeof(up), "%g", static_cast<double>(c.upscale));
		std::vector<std::pair<std::string, std::string>> updates = {
			{"upscale_multiplier", up},
			{"HWDownloadMode", std::to_string(c.readbacks)},
			{"EmuCore/Speedhacks/EECycleRate", std::to_string(c.ee_rate)},
			{"EmuCore/Speedhacks/EECycleSkip", std::to_string(c.ee_skip)},
			{"MaxAnisotropy", std::to_string(c.aniso)},
			{"fxaa", c.fxaa ? "true" : "false"},
			{"deinterlace_mode", std::to_string(c.deinterlace)},
			{"VsyncEnable", c.vsync ? "true" : "false"},
			{"Caliza/AutoPerfAssist", "false"},
		};
		// Bare key: WriteIniKeyMap stores it as EmuCore/GS/pgsSuperSampling, the same name
		// Pcsx2Config wraps (settings_schema has no separate key for this). Always written
		// on PGS, including 0, so X2 cannot survive a later 1x or 2x choice.
		if (g_orbis_pgs)
			updates.emplace_back("pgsSuperSampling", std::to_string(c.pgs_ss));
		const std::string cur = ReadFile(ini);
		if (!WriteIniKeyMap(ini, cur.empty() ? original : cur, updates))
			return false;
		auto_perf_guard.MarkOverridden();
		g_orbis_gsini_reload.store(1, std::memory_order_release);
		return WaitApplied(c);
	};

	Candidate best;
	best.upscale = 1.0f;
	best.readbacks = 0;
	best.aniso = 0;
	best.fxaa = false;
	best.deinterlace = 0; // Automatic clean deinterlace
	best.vsync = true;

	// Step 1: 1x baseline with clean deinterlace + VSync (never touches TVShader/CRT).
	TuneStatus("TUNE: 1x BASELINE", "MEASURING - PLAY!");
	if (!apply(best))
	{
		restore_original(g_tune_cancel.load() ? "AUTO-TUNE CANCELLED" : "TUNE FAILED", "SETTINGS RESTORED");
		return;
	}
	MeasureResult base_m = Measure(kMeasureSeconds);
	printf("[smarttune] 1x accurate: avg %.1f%%, dips %d -> %s\n", base_m.avg, base_m.dips, base_m.Passes() ? "pass" : "fail");
	fflush(stdout);
	if (g_tune_cancel.load(std::memory_order_acquire))
	{
		restore_original("AUTO-TUNE CANCELLED", "SETTINGS RESTORED");
		return;
	}

	bool baseline_passed = base_m.Passes();
	float best_avg = base_m.avg;
	if (!baseline_passed && !g_orbis_pgs)
	{
		// Test whether GPU readbacks (Don't wait) recover full speed at 1x.
		// Hardware renderer only: paraLLEl-GS never reads GSConfig.HWDownloadMode.
		Candidate fast_rb = best;
		fast_rb.readbacks = 3;
		TuneStatus("TUNE: FAST READBACKS", "MEASURING 1x - PLAY!");
		if (apply(fast_rb))
		{
			MeasureResult rb_m = Measure(kMeasureSeconds);
			printf("[smarttune] 1x fast readbacks: avg %.1f%%, dips %d -> %s\n", rb_m.avg, rb_m.dips, rb_m.Passes() ? "pass" : "fail");
			fflush(stdout);
			if (rb_m.Passes() || rb_m.avg > best_avg + 6.0f)
			{
				best = fast_rb;
				best_avg = rb_m.avg;
				baseline_passed = rb_m.Passes();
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
			if (apply(trial))
			{
				MeasureResult cm = Measure(kMeasureSeconds);
				printf("[smarttune] %s: avg %.1f%%, dips %d -> %s\n", ct.label, cm.avg, cm.dips, cm.Passes() ? "pass" : "fail");
				fflush(stdout);
				if (cm.Passes() || cm.avg > best_avg + 6.0f)
				{
					best = trial;
					best_avg = cm.avg;
					baseline_passed = cm.Passes();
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
		if (best.readbacks == 3 || best.ee_rate < 0)
		{
			apply(best);
			snprintf(line1, sizeof(line1), "SAVED: 1x%s%s", best.ee_skip ? " + TURBO" : (best.ee_rate < 0 ? " + FAST CPU" : ""),
				best.readbacks == 3 ? " + FAST RB" : "");
			TuneStatus(line1, "BEST SPEED FOUND");
			SleepCancelableMs(5000);
			TuneStatusOff();
			return;
		}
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
	const ResRung* ladder = g_orbis_pgs ? ladder_pgs : ladder_hw;
	const int ladder_n = g_orbis_pgs ? 2 : 2;
	for (int li = 0; li < ladder_n; li++)
	{
		const ResRung& rung = ladder[li];
		Candidate trial = best;
		trial.upscale = rung.upscale;
		trial.pgs_ss = rung.pgs_ss;
		TuneStatus(rung.osd, "MEASURING - PLAY!");
		if (!apply(trial))
		{
			if (g_tune_cancel.load(std::memory_order_acquire))
			{
				restore_original("AUTO-TUNE CANCELLED", "SETTINGS RESTORED");
				return;
			}
			break;
		}
		MeasureResult m = Measure(kMeasureSeconds);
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
			if (apply(trial))
			{
				MeasureResult m = Measure(kMeasureSeconds);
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
			if (apply(trial))
			{
				MeasureResult m = Measure(kMeasureSeconds);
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

	// Persist and apply final winner (never alters TVShader/CRT).
	if (!apply(best))
	{
		restore_original("TUNE FAILED", "CANNOT SAVE SETTINGS");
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

void StartTuneThread()
{
	bool expected = false;
	if (!g_tune_running.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
		return;
	g_tune_cancel.store(false, std::memory_order_release);
	std::lock_guard<std::mutex> lock(g_tune_thread_mtx);
	if (g_tune_thread.joinable())
		g_tune_thread.join();
	g_tune_thread = std::thread([] { TuneThread(3); });
}
} // namespace

bool OrbisSmartTuneIsRunning()
{
	return g_tune_running.load(std::memory_order_acquire);
}

void OrbisSmartTuneCancel()
{
	if (g_tune_running.load(std::memory_order_acquire))
		g_tune_cancel.store(true, std::memory_order_release);
}

bool OrbisSmartTuneCancelAndWait(int timeout_ms)
{
	if (g_tune_running.load(std::memory_order_acquire))
		g_tune_cancel.store(true, std::memory_order_release);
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
	StartTuneThread();
}

// Legacy boot-flag entry point kept for compatibility.
void OrbisSmartTuneStart()
{
	StartTuneThread();
}
