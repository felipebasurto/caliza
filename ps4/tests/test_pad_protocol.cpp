// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the real DualShock 2 serial responses, not just the PS4 remapper.
#include "SIO/Pad/PadDualshock2.h"
#include "SIO/Pad/PadGuitar.h"
#include "SIO/Pad/PadJogcon.h"
#include "SIO/Pad/PadNegcon.h"
#include "SIO/Pad/PadPopn.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Sio.h"
#include "SIO/Sio0.h"
#include "Input/InputManager.h"
#include "Host.h"
#include "common/Console.h"
#include "ps4/include/CalizaPadInput.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>

ConsoleLogWriter<LOGLEVEL_INFO> Console;
LOGLEVEL Log::GetMaxLevel() { return LOGLEVEL_ERROR; }
void Log::Write(LOGLEVEL, ConsoleColors, std::string_view) {}
void Log::Writef(LOGLEVEL, ConsoleColors, const char*, ...) {}
void Log::Writev(LOGLEVEL, ConsoleColors, const char*, va_list) {}
void Log::WriteFmtArgs(LOGLEVEL, ConsoleColors, fmt::string_view, fmt::format_args) {}
void pxOnAssertFail(const char*, int, const char*, const char*) { std::abort(); }
std::string_view Host::TranslateToStringView(std::string_view, std::string_view msg) { return msg; }
void Host::AddKeyedOSDMessage(std::string, std::string, float) {}
Sio0 g_Sio0;
Sio0::Sio0() = default;
Sio0::~Sio0() = default;
void Sio0::SetAcknowledge(bool) {}
static unsigned generation = 0;
unsigned Pad::GetControllerGeneration() { return generation; }
std::tuple<u32, u32> sioConvertPadToPortAndSlot(u32 slot) { return {slot, 0}; }
static float large_motor, small_motor;
void InputManager::SetPadVibrationIntensity(u32, float large, float small)
{
	large_motor = large;
	small_motor = small;
}

namespace
{
using DS = PadDualshock2;
using Packet = std::array<u8, 21>;
unsigned failures;

void Check(bool ok, const char* what)
{
	if (!ok)
	{
		std::fprintf(stderr, "FAIL: %s\n", what);
		++failures;
	}
}

Packet Exchange(PadBase& pad, u8 command, u8 a = 0, u8 b = 0, u8 c = 0)
{
	Packet data{0xff, command, 0, a, b, c};
	pad.SoftReset();
	const size_t length = command == 0x42 && pad.GetType() == Pad::ControllerType::DualShock2 ? 21 :
		command == 0x42 && pad.GetType() == Pad::ControllerType::Popn ? 5 : 9;
	for (size_t i = 1; i < length; ++i)
		data[i] = pad.SendCommandByte(data[i]);
	return data;
}

void Configure(DS& pad)
{
	Exchange(pad, 0x43, 1);
	Exchange(pad, 0x44, 1, 3);
	Exchange(pad, 0x4d, 0, 1);
	Exchange(pad, 0x4f, 0xff, 0xff, 3);
	Exchange(pad, 0x43);
	const auto p = Exchange(pad, 0x42);
	Check(p[1] == 0x79 && p[2] == 0x5a && p[3] == 0xff && p[4] == 0xff, "pressure mode handshake");
}

void CheckPressure()
{
	DS pad(0, 0);
	Configure(pad);
	pad.SetPressureModifier(0.5f);
	pad.Set(DS::PAD_TRIANGLE, 0.20f);
	pad.Set(DS::PAD_CROSS, 1.0f);
	pad.Set(DS::PAD_L2, 0.75f);
	pad.Set(DS::PAD_PRESSURE, 0.0f); // neutral full snapshot after a reconnect
	auto p = Exchange(pad, 0x42);
	Check(p[13] == 51 && p[15] == 255 && p[19] == 191, "neutral modifier preserves partial buttons on reconnect");
	pad.Set(DS::PAD_PRESSURE, 1.0f);
	pad.Set(DS::PAD_PRESSURE, 1.0f);
	p = Exchange(pad, 0x42);
	Check(p[13] == 25 && p[15] == 127 && p[19] == 191 && !(p[4] & 0x51),
		"repeated modifier press scales once and never changes an analog trigger");
	pad.SetPressureModifier(0.25f);
	Check(Exchange(pad, 0x42)[15] == 63, "live modifier amount applies to held buttons");
	pad.Set(DS::PAD_PRESSURE, 0);
	Check(Exchange(pad, 0x42)[13] == 51, "release restores the original value exactly");
	for (unsigned i = 1; i <= 255; ++i)
	{
		pad.Set(DS::PAD_SQUARE, i / 255.0f);
		const u8 original = Exchange(pad, 0x42)[16];
		pad.Set(DS::PAD_PRESSURE, 1);
		pad.Set(DS::PAD_PRESSURE, 0);
		if (Exchange(pad, 0x42)[16] != original)
		{
			Check(false, "all 255 pressure levels survive modifier round trips");
			break;
		}
	}
	pad.Set(DS::PAD_PRESSURE, 1);
	pad.SetRawPressureButton(DS::PAD_SQUARE, {true, 77});
	Check(Exchange(pad, 0x42)[16] == 77, "recorded pressure is not scaled a second time");
	pad.Set(DS::PAD_SQUARE, 1);
	Check(Exchange(pad, 0x42)[16] == 63, "live input replaces recorded pressure");
	pad.SetPressureModifier(NAN);
	Check(Exchange(pad, 0x42)[16] == 127, "invalid modifier uses the controller default");
}

void CheckStickDeadzone()
{
	DS pad(0, 0);
	Configure(pad);
	pad.SetAxisScale(0.20f, 1.0f);
	for (u32 bind = DS::PAD_L_UP; bind <= DS::PAD_R_LEFT; ++bind)
	{
		pad.Set(bind, 0.1f);
		const auto p = Exchange(pad, 0x42);
		Check(p[5] == 127 && p[6] == 127 && p[7] == 127 && p[8] == 127, "deadzone covers every cardinal direction");
		pad.Set(bind, 0);
	}
	pad.Set(DS::PAD_L_UP, 0.16f);
	pad.Set(DS::PAD_L_RIGHT, 0.16f);
	const auto p = Exchange(pad, 0x42);
	Check(p[7] > 127 && p[8] < 127, "diagonal outside the deadzone remains responsive");
}

void CheckModeAndRumble()
{
	DS pad(0, 0);
	pad.Set(DS::PAD_ANALOG, 1);
	pad.Set(DS::PAD_CROSS, 1);
	pad.Set(DS::PAD_ANALOG, 1);
	Check(pad.IsAnalogLightEnabled(), "a held analog button cannot toggle twice after a face button");
	pad.Set(DS::PAD_ANALOG, 0);
	pad.Set(DS::PAD_ANALOG, 1);
	Check(!pad.IsAnalogLightEnabled(), "release arms the next toggle");
	pad.Set(DS::PAD_CROSS, 0);
	Configure(pad);
	pad.SetVibrationScale(0, 0.25f);
	pad.SetVibrationScale(1, 0.75f);
	Exchange(pad, 0x42, 1, 128);
	Check(std::abs(large_motor - (128.0f / 255.0f * 0.25f)) < 1e-6f && small_motor == 0.75f,
		"large and small motors use their own configured scales");
	Exchange(pad, 0x42, 2, 0);
	Check(large_motor == 0 && small_motor == 0, "small motor uses bit zero");
}

void CheckMappedPackets()
{
	using namespace orbis_padmap;
	DS pad(1, 0);
	Configure(pad);
	Config config;
	config.target[S_TOUCHPAD] = T_TRIANGLE;
	config.pressure[S_TOUCHPAD] = 0.2f;
	config.target[S_L3] = T_PRESSURE;
	State state;
	state.buttons = 0x00100000 | 0x4000;
	state.lx = 255;
	state.ry = 0;
	state.r2 = 131;
	auto& port = CalizaPad::ports[1];
	port.Publish(Apply(config, state));
	auto p = Exchange(pad, 0x42);
	Check(p[13] == 51 && p[15] == 255 && p[20] == 131 && p[6] == 0 && p[7] == 255,
		"touchpad light press, full Cross, trigger and both sticks reach the game");
	state.buttons |= 2;
	port.Publish(Apply(config, state));
	pad.SoftReset();
	for (int i = 1; i <= 20; ++i)
	{
		if (i == 5)
			port.Publish({}); // interrupt the transaction after the digital bits
		p[i] = pad.SendCommandByte(i == 1 ? 0x42 : 0);
	}
	Check(!(p[4] & 0x50) && p[13] == 25 && p[15] == 127 && p[20] == 131 && p[7] == 255,
		"disconnect between digital and pressure bytes does not tear a packet");
	p = Exchange(pad, 0x42);
	Check(p[4] == 0xff && p[7] == 127 && !p[13] && !p[15] && !p[20], "disconnect releases the next packet");
	port.Publish(Apply(config, state));
	Exchange(pad, 0x42);
	DS replacement(1, 0);
	++generation;
	p = Exchange(replacement, 0x42);
	Check(p[13] == 25 && p[15] == 127 && p[7] == 255, "a recreated pad receives unchanged held inputs");
	DS toggle(2, 0);
	Out tapped;
	tapped.value[T_ANALOG] = 1;
	CalizaPad::ports[2].Publish(tapped);
	CalizaPad::ports[2].Publish({});
	Check(Exchange(toggle, 0x42)[1] == 0x73 && Exchange(toggle, 0x42)[1] == 0x73, "short Analog tap toggles exactly once");
}

void CheckControllerTypeNames()
{
	Check(Pad::ControllerTypeFromName("None") == Pad::ControllerType::NotConnected, "None controller type name");
	Check(Pad::ControllerTypeFromName(PadDualshock2::ControllerInfo.name) == Pad::ControllerType::DualShock2,
		"DualShock 2 serializable type name");
	Check(Pad::ControllerTypeFromName(PadGuitar::ControllerInfo.name) == Pad::ControllerType::Guitar,
		"guitar serializable type name");
	Check(Pad::ControllerTypeFromName(PadJogcon::ControllerInfo.name) == Pad::ControllerType::Jogcon,
		"Jogcon serializable type name");
	Check(Pad::ControllerTypeFromName(PadNegcon::ControllerInfo.name) == Pad::ControllerType::Negcon,
		"neGcon serializable type name");
	Check(Pad::ControllerTypeFromName(PadPopn::ControllerInfo.name) == Pad::ControllerType::Popn,
		"Pop'n serializable type name");
	Check(!Pad::ControllerTypeFromName("namco").has_value(), "invalid controller type disconnects instead of aliasing");
}

void CheckGuitar()
{
	using namespace orbis_padmap;
	PadGuitar guitar(3, 0);
	Exchange(guitar, 0x43, 1);
	Check(Exchange(guitar, 0x45)[3] == 1, "guitar identifies as a guitar");
	Exchange(guitar, 0x44, 1, 3);
	Exchange(guitar, 0x43);
	guitar.SetAxisScale(0.1f, 1.0f);
	auto& port = CalizaPad::ports[3];
	State state;
	state.buttons = 0x10 | 0x2000 | 0x8;
	state.r2 = 255;
	state.ly = 69;
	port.Publish(Apply(Config{}, state));
	const auto p = Exchange(guitar, 0x42);
	Check(p[1] == 0x73 && p[3] == 0x67 && p[4] == 0xdd, "guitar strum up, Start and red/green chord");
	Check(p[8] > 0 && p[8] < 127, "a partial whammy movement survives a nonzero deadzone");
	state.ly = 0;
	port.Publish(Apply(Config{}, state));
	Check(Exchange(guitar, 0x42)[8] == 0, "full whammy range");
	port.Publish({});
	Check(Exchange(guitar, 0x42)[8] == 127, "released whammy");
}

void CheckSpecialtyPads()
{
	using namespace orbis_padmap;
	const Config config;
	PadPopn popn(5, 0);
	CalizaPad::ports[5].Publish({});
	auto p = Exchange(popn, 0x42);
	Check(p[1] == 0x41 && p[3] == 0x1f && p[4] == 0xff, "Pop'n controller identification chord");
	State popn_state;
	popn_state.buttons = 0x10 | 0x400 | 0x4000;
	CalizaPad::ports[5].Publish(Apply(config, popn_state));
	p = Exchange(popn, 0x42);
	Check(p[3] == 0x0f && p[4] == 0xbb, "Pop'n yellow, red and blue chord");

	PadNegcon twist(6, 0);
	PadJogcon jog(7, 0);
	State twist_state;
	twist_state.buttons = 0x4000;
	twist_state.l2 = 255;
	for (u8 x : {128, 0, 255, 128})
	{
		twist_state.lx = x;
		for (unsigned slot : {6u, 7u})
			CalizaPad::ports[slot].Publish(Apply(config, twist_state));
		p = Exchange(twist, 0x42);
		Check(p[1] == 0x23 && p[5] == x && p[6] == 255 && p[7] == 0 && p[8] == 255,
			"neGcon twist and analog buttons");
		p = Exchange(jog, 0x42);
		const s16 dial = static_cast<s16>(p[5] | (p[6] << 8));
		Check(p[1] == 0xe3 && dial == (x == 128 ? 0 : x == 0 ? -255 : 255), "Jogcon signed dial");
	}
}

void CheckConcurrentPoll()
{
	using namespace orbis_padmap;
	DS pad(4, 0);
	Configure(pad);
	auto& port = CalizaPad::ports[4];
	Out a, b;
	a.value[T_CROSS] = 1;
	a.lx = 255;
	b.value[T_SQUARE] = 1;
	b.lx = 0;
	port.Publish(a);
	std::atomic<bool> done{false};
	std::thread producer([&] {
		while (!done.load(std::memory_order_relaxed))
		{
			port.Publish(a);
			port.Publish(b);
		}
	});
	for (int n = 0; n < 10000; ++n)
	{
		const auto p = Exchange(pad, 0x42);
		if ((p[4] == 0xbf && p[15] == 255 && p[16] == 0 && p[7] == 255) ||
			(p[4] == 0x7f && p[15] == 0 && p[16] == 255 && p[7] == 0))
			continue;
		Check(false, "concurrent SIO poll returned a mixed sample");
		break;
	}
	done.store(true, std::memory_order_relaxed);
	producer.join();
}
} // namespace

int main()
{
	CheckControllerTypeNames();
	CheckPressure();
	CheckStickDeadzone();
	CheckModeAndRumble();
	CheckMappedPackets();
	CheckGuitar();
	CheckSpecialtyPads();
	CheckConcurrentPoll();
	std::printf("PS4 input to DualShock 2, guitar, Pop'n, neGcon and Jogcon: %s\n", failures ? "FAIL" : "PASS");
	return failures ? 1 : 0;
}
