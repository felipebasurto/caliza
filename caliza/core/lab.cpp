// SPDX-License-Identifier: GPL-3.0-or-later
#include "lab.h"
#include "lab_trials.h"
#include <algorithm>
#include <charconv>
#include <string_view>

namespace caliza::lab
{
Controller& Instance()
{
	static Controller controller;
	return controller;
}

bool ValidKey(const std::string& key)
{
	return key.size() == 64 && key.find_first_not_of("0123456789abcdef") == std::string::npos;
}

void Controller::Attach(Backend& backend)
{
	std::lock_guard lock(m_mutex);
	m_menu = &backend;
}

void Controller::Event(const CommandEvent& event)
{
	std::lock_guard lock(m_mutex);
	if (m_command && event.command == m_command &&
		(event.status == CommandStatus::Failed || event.status == CommandStatus::Cancelled))
	{
		m_error = event.message.empty() ? "launch rejected" : event.message;
		m_command = 0;
		m_run.clear();
	}
}

void Controller::Detach(const ConsoleLaunchRequest& launch)
{
	std::lock_guard lock(m_mutex);
	m_menu = nullptr;
	m_owned = m_command && launch.command == m_command && launch.kind == ConsoleLaunchRequest::Kind::Game;
	if (!m_owned)
		m_run.clear();
}

bool Controller::Catalog(Snapshot& snapshot)
{
	std::lock_guard lock(m_mutex);
	if (!m_menu || m_command || m_exit)
		return false;
	snapshot = m_menu->GetSnapshot();
	return true;
}

bool Controller::Launch(const std::string& id, const std::string& run, bool seeded, const std::string& supervision,
	bool profile_ee)
{
	std::lock_guard lock(m_mutex);
	if (!supervision.empty() && supervision != "gym" && supervision != "compat")
		return false;
	if (!m_menu || m_command || m_exit || !ValidKey(run) || id.empty())
		return false;
	const auto snapshot = m_menu->GetSnapshot();
	const auto found = std::find_if(snapshot.games.begin(), snapshot.games.end(),
		[&](const GameEntry& g) { return g.id == id && g.can_launch && !g.hidden && !g.damaged; });
	if (found == snapshot.games.end())
		return false;
	Command cmd;
	cmd.type = CommandType::LaunchGame;
	cmd.id = id;
	m_command = m_menu->Post(cmd);
	if (!m_command)
		return false;
	m_run = run;
	m_seeded = seeded;
	m_profile_ee = profile_ee;
	m_supervised = !supervision.empty();
	m_compat = supervision == "compat" || (m_supervised && TryCompatibility(found->serial));
	m_contact = Clock::now();
	m_error.clear();
	return true;
}

bool Controller::ExitMenu()
{
	std::lock_guard lock(m_mutex);
	return m_menu && !m_command && !m_exit.exchange(true);
}

std::string Controller::Run()
{
	std::lock_guard lock(m_mutex);
	return m_run;
}

std::string Controller::Failure()
{
	std::lock_guard lock(m_mutex);
	return m_error;
}

void Controller::Heartbeat(const std::string& run, Clock::time_point now)
{
	std::lock_guard lock(m_mutex);
	if (Supervised() && run == m_run && !m_stopping)
		m_contact = now;
}

Controller::Recovery Controller::Watch(Clock::time_point now, uint64_t frames, bool running, bool card_busy)
{
	std::lock_guard lock(m_mutex);
	if (!Supervised())
		return Recovery::None;
	if (m_checkpoint.pending || !running || card_busy || !m_return || frames != m_last_frames)
	{
		m_last_frames = frames;
		m_stalled = now;
	}
	if (!running || card_busy || m_checkpoint.pending)
		return Recovery::None;
	if (!m_stopping && now - m_contact >= std::chrono::seconds(120))
	{
		m_stopping = true;
		m_release = {};
		m_return = true;
		return Recovery::Return;
	}
	// Only claim an unconsumed CPU request. Never race normal VM shutdown,
	// which is responsible for flushing the cards, NVRAM and pipeline cache.
	if (m_return && now - m_stalled >= std::chrono::seconds(60) && m_return.exchange(false))
		return Recovery::Reload;
	return Recovery::None;
}

bool Controller::Return(const std::string& run)
{
	std::lock_guard lock(m_mutex);
	if (!m_owned || m_stopping || m_checkpoint.pending || m_run != run)
		return false;
	m_release = {};
	m_stopping = true;
	m_stalled = Clock::now();
	m_return = true;
	return true;
}

bool Controller::Press(const std::string& run, const std::string& body)
{
	// Decimal button mask, four unsigned stick coordinates, hold time in ms.
	std::string_view remaining(body);
	unsigned fields[6]{};
	for (unsigned i = 0; i < 6; ++i)
	{
		const auto end = remaining.data() + remaining.size();
		const auto parsed = std::from_chars(remaining.data(), end, fields[i]);
		if (parsed.ec != std::errc{} || (i == 5 ? parsed.ptr != end : parsed.ptr == end || *parsed.ptr != ' '))
			return false;
		if (i != 5)
			remaining.remove_prefix(parsed.ptr - remaining.data() + 1);
	}
	if ((fields[0] & ~0x4000fffeu) || fields[5] < 16 || fields[5] > 10000 ||
		std::any_of(fields + 1, fields + 5, [](unsigned f) { return f > 255; }))
		return false;
	std::lock_guard lock(m_mutex);
	if (!m_owned || m_stopping || m_checkpoint.pending || m_run != run)
		return false;
	m_pad = {fields[0], uint8_t(fields[1]), uint8_t(fields[2]), uint8_t(fields[3]), uint8_t(fields[4])};
	m_release = Clock::now() + std::chrono::milliseconds(fields[5]);
	return true;
}

bool Controller::ReadPad(Pad& pad)
{
	if (!m_owned)
		return false;
	std::lock_guard lock(m_mutex);
	if (Clock::now() >= m_release)
		return false;
	pad = m_pad;
	return true;
}

uint32_t Controller::RequestCheckpoint(const std::string& run, bool save, const std::string& slot)
{
	std::lock_guard lock(m_mutex);
	if (!m_owned || m_stopping || m_run != run || m_checkpoint.pending || m_pending ||
		slot.size() != 1 || slot[0] < '2' || slot[0] > '9')
		return 0;
	m_release = {};
	m_frame.clear();
	m_checkpoint = {m_checkpoint.id + 1, slot[0] - '0', save, true, {}};
	m_queued = true;
	return m_checkpoint.id;
}

bool Controller::TakeCheckpoint(Checkpoint& job)
{
	if (!m_queued.load() || !m_queued.exchange(false))
		return false;
	std::lock_guard lock(m_mutex);
	job = m_checkpoint;
	return true;
}

void Controller::FinishCheckpoint(const std::string& error)
{
	std::lock_guard lock(m_mutex);
	m_checkpoint.error = error;
	m_checkpoint.pending = false;
}

Checkpoint Controller::LastCheckpoint()
{
	std::lock_guard lock(m_mutex);
	return m_checkpoint;
}

bool Controller::RequestFrame(const std::string& run)
{
	std::lock_guard lock(m_mutex);
	if (!m_owned || m_stopping || m_checkpoint.pending || m_run != run || m_pending)
		return false;
	m_frame.clear();
	m_pending = true;
	m_capture = true;
	return true;
}

void Controller::PublishFrame(uint32_t width, uint32_t height, std::vector<uint32_t>&& pixels)
{
	// Transfer ownership only. The HTTP worker packs RGB after releasing the lock.
	std::lock_guard lock(m_mutex);
	if (width && height && width <= 640 && height <= 480 && pixels.size() == width * height)
	{
		m_frame = std::move(pixels);
		m_width = width;
		m_height = height;
	}
	else
		m_frame.clear();
	m_pending = false;
}

bool Controller::ReadFrame(const std::string& run, std::string& frame)
{
	std::vector<uint32_t> pixels;
	uint32_t width, height;
	{
		std::lock_guard lock(m_mutex);
		if (!m_owned || m_run != run || m_pending)
			return false;
		pixels.swap(m_frame);
		width = m_width;
		height = m_height;
	}
	frame.clear();
	if (pixels.empty())
		return true;
	frame = "P6\n" + std::to_string(width) + " " + std::to_string(height) + "\n255\n";
	const auto offset = frame.size();
	frame.resize(offset + 3 * pixels.size());
	auto* rgb = reinterpret_cast<unsigned char*>(frame.data() + offset);
	for (const auto pixel : pixels)
	{
		*rgb++ = static_cast<unsigned char>(pixel);
		*rgb++ = static_cast<unsigned char>(pixel >> 8);
		*rgb++ = static_cast<unsigned char>(pixel >> 16);
	}
	return true;
}
} // namespace caliza::lab
