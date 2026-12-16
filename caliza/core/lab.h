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

class Controller
{
public:
	using Clock = std::chrono::steady_clock;
	void Attach(Backend& backend);
	void Event(const CommandEvent& event);
	void Detach(const ConsoleLaunchRequest& launch);
	bool Catalog(Snapshot& snapshot);
	bool Launch(const std::string& id, const std::string& run);
	bool ExitMenu();
	bool Exiting() const { return m_exit.load(); }
	bool Owned() const { return m_owned.load(); }
	std::string Run();
	std::string Failure();
	bool Return(const std::string& run);
	bool TakeReturn() { return m_return.exchange(false); }
	bool Press(const std::string& run, const std::string& body);
	bool ReadPad(Pad& pad);
	bool RequestFrame(const std::string& run);
	bool TakeRequest() { return m_capture.exchange(false); }
	void PublishFrame(uint32_t width, uint32_t height, const std::vector<uint32_t>& pixels);
	bool ReadFrame(const std::string& run, std::string& frame);

private:
	std::mutex m_mutex;
	Backend* m_menu = nullptr;
	CommandId m_command = 0;
	std::string m_run, m_error;
	std::atomic<bool> m_owned{false}, m_return{false}, m_exit{false}, m_capture{false};
	bool m_stopping = false;
	Pad m_pad;
	Clock::time_point m_release{};
	std::string m_frame;
	bool m_pending = false;
};

Controller& Instance();
bool ValidKey(const std::string& key);
} // namespace caliza::lab
