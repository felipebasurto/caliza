// SPDX-License-Identifier: GPL-3.0-or-later
// Private PS4 test builds only. The web worker can queue a catalog selection,
// never a path to open. Only a matching backend handoff grants VM control.
#pragma once

#include "contract.h"
#include <atomic>
#include <chrono>
#include <mutex>

namespace caliza::lab
{
struct Pad
{
	uint32_t buttons = 0;
	uint8_t lx = 128, ly = 128, rx = 128, ry = 128;
};

struct Checkpoint
{
	uint32_t id = 0;
	int slot = 0;
	bool save = false, pending = false;
	std::string error;
};

class Controller
{
public:
	using Clock = std::chrono::steady_clock;
	void Attach(Backend& backend);
	void Event(const CommandEvent& event);
	void Detach(const ConsoleLaunchRequest& launch);
	bool Catalog(Snapshot& snapshot);
	bool Launch(const std::string& id, const std::string& run, bool seeded = false, const std::string& supervision = {},
		bool profile_ee = false);
	bool ProfileEE() const { return Owned() && m_profile_ee; }
	bool Supervised() const { return Owned() && m_supervised; }
	bool Compatibility() const { return Owned() && m_compat; }
	void SetPGS(bool active) { m_pgs = active; }
	bool PGS() const { return m_pgs.load(); }
	void Heartbeat(const std::string& run, Clock::time_point now);
	enum class Recovery { None, Return, Reload };
	Recovery Watch(Clock::time_point now, uint64_t frames, bool running, bool card_busy);
	bool Seeded() const { return Owned() && m_seeded; }
	bool ExitMenu();
	bool Exiting() const { return m_exit.load(); }
	bool Owned() const { return m_owned.load(); }
	std::string Run();
	std::string Failure();
	bool Return(const std::string& run);
	bool TakeReturn() { return m_return.exchange(false); }
	bool Press(const std::string& run, const std::string& body);
	bool ReadPad(Pad& pad);
	uint32_t RequestCheckpoint(const std::string& run, bool save, const std::string& slot);
	bool TakeCheckpoint(Checkpoint& job);
	void FinishCheckpoint(const std::string& error);
	Checkpoint LastCheckpoint();
	bool RequestFrame(const std::string& run);
	bool TakeRequest() { return m_capture.load(std::memory_order_relaxed) && m_capture.exchange(false); }
	void PublishFrame(uint32_t width, uint32_t height, std::vector<uint32_t>&& pixels);
	bool ReadFrame(const std::string& run, std::string& frame);

private:
	std::mutex m_mutex;
	Backend* m_menu = nullptr;
	CommandId m_command = 0;
	std::string m_run, m_error;
	std::atomic<bool> m_owned{false}, m_return{false}, m_exit{false}, m_capture{false};
	Checkpoint m_checkpoint;
	std::atomic<bool> m_queued{false};
	bool m_seeded = false, m_profile_ee = false; // immutable once m_owned is published
	bool m_supervised = false, m_compat = false;
	std::atomic<bool> m_pgs{false};
	Clock::time_point m_contact{}, m_stalled{};
	uint64_t m_last_frames = 0;
	bool m_stopping = false;
	Pad m_pad;
	Clock::time_point m_release{};
	std::vector<uint32_t> m_frame;
	uint32_t m_width = 0, m_height = 0;
	bool m_pending = false;
};

Controller& Instance();
bool ValidKey(const std::string& key);
} // namespace caliza::lab
