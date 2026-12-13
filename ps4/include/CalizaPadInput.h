// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "SIO/Pad/PadDualshock2.h"
#include "ps5/coreorbis/orbis-shims/OrbisPadMap.h"

#include <array>
#include <atomic>
#include <mutex>

namespace CalizaPad
{
// One physical sample per port. The polling thread never changes the emulated
// device while SIO is shifting out a packet, loading a state or changing ports.
class Input
{
	using Binding = GenericInputBinding;
	struct Sample
	{
		std::array<float, static_cast<size_t>(Binding::Count)> values{};
		float pressure = 0;
		unsigned analog_presses = 0;
	};

	std::mutex m_mutex;
	Sample m_latest;
	std::atomic<bool> m_pending{false};
	bool m_connected = false;

	// Consumer only.
	Sample m_applied;
	unsigned m_generation = 0;
	bool m_initialized = false;

public:
	void Publish(const orbis_padmap::Out& input)
	{
		using namespace orbis_padmap;
		static constexpr Binding targets[] = {
			Binding::Cross, Binding::Circle, Binding::Square, Binding::Triangle,
			Binding::L1, Binding::R1, Binding::L2, Binding::R2, Binding::L3, Binding::R3,
			Binding::Start, Binding::Select, Binding::DPadUp, Binding::DPadDown, Binding::DPadLeft, Binding::DPadRight,
			Binding::System};
		static_assert(std::size(targets) == T_PRESSURE && T_PRESSURE + 1 == T_COUNT);
		Sample sample;
		const auto set = [&](Binding key, float value) { sample.values[static_cast<size_t>(key)] = value; };
		for (size_t i = 0; i < std::size(targets); ++i)
			set(targets[i], input.value[i]);
		sample.pressure = input.value[T_PRESSURE];
		const auto axis = [&](int raw, Binding positive, Binding negative) {
			// Keep the platform's ten-count drift allowance and the asymmetric
			// endpoints of the 0..255 sticks (128 is neutral).
			const int d = raw - 128;
			if (d > 10)
				set(positive, (d - 10) / 117.0f);
			else if (d < -10)
				set(negative, (-d - 10) / 118.0f);
		};
		axis(input.lx, Binding::LeftStickRight, Binding::LeftStickLeft);
		axis(input.ly, Binding::LeftStickDown, Binding::LeftStickUp);
		axis(input.rx, Binding::RightStickRight, Binding::RightStickLeft);
		axis(input.ry, Binding::RightStickDown, Binding::RightStickUp);

		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_connected && sample.values == m_latest.values && sample.pressure == m_latest.pressure)
			return;
		// The analog-mode toggle is edge triggered. Preserve a short tap
		// even if the button has already been released by the next poll.
		constexpr size_t analog = static_cast<size_t>(Binding::System);
		sample.analog_presses = m_latest.analog_presses + (sample.values[analog] && !m_latest.values[analog]);
		m_latest = sample;
		m_connected = true;
		m_pending.store(true, std::memory_order_release);
	}

	void BeginPacket(PadBase& pad, unsigned generation)
	{
		const bool refresh = !m_initialized || generation != m_generation;
		if (!refresh && !m_pending.load(std::memory_order_acquire))
			return;
		Sample sample;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (!m_connected)
				return;
			sample = m_latest;
			m_pending.store(false, std::memory_order_relaxed);
		}
		// Each peripheral has its own bind indices. In particular, the guitar's
		// index 0 is strum up, not a DualShock face or shoulder button.
		for (const InputBindingInfo& binding : pad.GetInfo().bindings)
		{
			if (binding.bind_type != InputBindingInfo::Type::Button &&
				binding.bind_type != InputBindingInfo::Type::HalfAxis && binding.bind_type != InputBindingInfo::Type::Axis)
				continue;
			const auto key = binding.generic_mapping;
			if (key == Binding::Unknown || key >= Binding::Count)
				continue;
			const size_t index = static_cast<size_t>(key);
			if (key == Binding::System && pad.GetType() == Pad::ControllerType::DualShock2)
			{
				const unsigned edges = sample.analog_presses - m_applied.analog_presses;
				if (edges & 1)
				{
					pad.Set(binding.bind_index, 0);
					pad.Set(binding.bind_index, 1);
				}
				if (!sample.values[index] || (refresh && !edges))
					pad.Set(binding.bind_index, sample.values[index]);
			}
			else if (refresh || sample.values[index] != m_applied.values[index])
				pad.Set(binding.bind_index, sample.values[index]);
		}
		if (pad.GetType() == Pad::ControllerType::DualShock2 && (refresh || sample.pressure != m_applied.pressure))
			pad.Set(PadDualshock2::PAD_PRESSURE, sample.pressure);
		m_applied = sample;
		m_generation = generation;
		m_initialized = true;
	}
};

inline std::array<Input, Pad::NUM_CONTROLLER_PORTS> ports;
} // namespace CalizaPad
