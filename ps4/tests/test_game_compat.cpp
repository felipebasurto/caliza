// SPDX-License-Identifier: GPL-3.0+
// Host checks for the same drive, voice register and VU logic used on PS4.
#include "CDVD/DiscIdentity.h"
#include "CDVD/DriveTiming.h"
#include "SPU2/defs.h"
#include "VU.h"
#include "ps4/include/CalizaTune.h"

#include <cassert>
#include <cstdio>
#include <fstream>
#include <set>

V_Core Cores[2];
V_SPDIF Spdif;
s16 spu2regs[0x10000 / sizeof(s16)];
static unsigned irq_mask = 0;

void SetIrqCall(int core)
{
	irq_mask |= 1u << core;
}

s16 spu2M_Read(u32 addr)
{
	assert(addr < 0x100000);
	return static_cast<s16>(addr ^ 0x1254);
}

static void CheckKeys()
{
	for (unsigned core = 0; core < 2; ++core)
	{
		for (unsigned port : {REG_S_KON, REG_S_KOFF})
		{
			const unsigned reg = (core * SPU2_CORE1 + port) / 2;
			auto& pending = port == REG_S_KON ? Cores[core].PendingKeyOn : Cores[core].PendingKeyOff;
			SPU2::LatchVoiceKey(core, port, 0x01);
			SPU2::LatchVoiceKey(core, port, 0x20);
			SPU2::LatchVoiceKey(core, port + 2, 0x8001);
			SPU2::LatchVoiceKey(core, port + 2, 0xff80);
			assert(pending == 0x810021);
			assert(*regtable[reg] == 0x20 && *regtable[reg + 1] == 0xff80);
			pending = 0; // tick consumes the requests, not the readable registers
			assert(*regtable[reg] == 0x20 && *regtable[reg + 1] == 0xff80);
			SPU2::LatchVoiceKey(core, port, 0);
			SPU2::LatchVoiceKey(core, port + 2, 0);
			assert(pending == 0 && *regtable[reg] == 0 && *regtable[reg + 1] == 0);
		}
	}

	u16 data = 0;
	Cores[0].TSA = 7;
	Cores[1].TSA = 0xfffff;
	Cores[0].IRQEnable = true;
	Cores[0].IRQA = 0xfffff;
	assert(!SPU2::ReadTransferPort(0x1f8001ac, data));
	assert(!SPU2::ReadTransferPort(0x1f9001ae, data));
	assert(SPU2::ReadTransferPort(0x1f9005ac, data));
	assert(data == 0xedab && Cores[1].TSA == 0 && Cores[0].TSA == 7 && irq_mask == 1);
	assert(SPU2::ReadTransferPort(0x1f9001ac, data));
	assert(data == 0x1253 && Cores[0].TSA == 8 && Cores[1].TSA == 0);
}

static void CheckDrive()
{
	constexpr unsigned clock = 36864000;
	for (bool cd : {false, true})
	{
		const unsigned max_speed = cd ? 24 : 4;
		const auto cycles = CDVDTiming::RotationCycles(cd, max_speed, clock);
		const auto expected = (clock * 60u) / (cd ? 5136 : 2280);
		assert(cycles >= expected - 1 && cycles <= expected + 1);
		assert(CDVDTiming::TransitionCycles(cd, cycles, cycles, clock) == 0);
		assert(CDVDTiming::TransitionCycles(cd, 0, cycles, clock) == 0);
		const int change = CDVDTiming::TransitionCycles(cd, cycles, cycles * 2, clock);
		assert(change == CDVDTiming::TransitionCycles(cd, cycles * 2, cycles, clock));
		assert(std::abs(change - static_cast<int>(clock / 6)) < 32);
	}
	assert(!CDVDTiming::InReadAhead(100, 99, 8));
	assert(CDVDTiming::InReadAhead(100, 107, 8));
	assert(!CDVDTiming::InReadAhead(100, 108, 8));
	assert(!CDVDTiming::InReadAhead(100, 100, 0));
}

static void CheckDiscIdentity(const char* database)
{
	using namespace DiscIdentity;
	const auto info = Parse("\xef\xbb\xbf# BOOT2 = fake\rboot2 = \"CDROM0:/DIR/slus_217.82B;2\"\r"
		"BOOT=cdrom:\\PSX.EXE;1\nVER = 1.02\r\nVMODE=NTSC");
	assert(info.ps2 && info.executable == "cdrom0:/DIR/slus_217.82B;2");
	assert(info.version == "1.02" && info.video_mode == "NTSC");
	assert(Serial(info.executable) == "SLUS-21782B");
	assert(PS2Serial("BOOT2=cdrom:SLUS_200.10;1") == "SLUS-20010");
	assert(PS2Serial("BOOT2=cdrom0:\\folder\\SCES_542.06;1") == "SCES-54206");
	assert(PS2Serial("BOOT2=cdrom0:\\FVGK_000.7;1") == "FVGK-0007");
	assert(PS2Serial("BOOT2=cdrom0:\\DMP_P20.5;1") == "DMP-P205");
	assert(PS2Serial("BOOT2=cdrom0:\\SLUS-206.43BD;2;1") == "SLUS-20643BD");
	assert(PS2Serial("BOOT2=cdrom0:\\PKP2_007.02;1") == "PKP2-00702");
	assert(PS2Serial("NOTBOOT2=cdrom0:\\SLUS_200.10;1").empty());
	assert(PS2Serial("BOOT=cdrom:\\SLUS_200.10;1").empty());
	assert(PS2Serial("BOOT2=cdrom0:\\SAMPLE.ELF;1").empty());
	assert(IsSystemCnf("System.Cnf;1") && !IsSystemCnf("SYSTEM.CNF.BAK"));

	std::ifstream input(database);
	assert(input);
	std::set<std::string> ids;
	std::string line;
	while (std::getline(input, line))
	{
		if (line.empty() || line.front() == '#' || line.front() == ' ')
			continue;
		const auto serial = line.substr(0, line.find(':'));
		assert(ids.insert(serial).second);
		assert(Serial(serial) == serial);
		std::string elf = serial;
		const size_t split = elf.find('-');
		elf[split] = '_';
		elf.insert(split + 4, ".");
		assert(PS2Serial("BOOT2=cdrom0:\\" + elf + ";1\r\n") == serial);
	}
	assert(ids.size() >= 12917);
	std::printf("Disc identity: %zu unique GameIndex serials round-trip\n", ids.size());
}

static void CheckFlags()
{
	VURegs vu{};
	auto& status = vu.VI[REG_STATUS_FLAG].UL;
	status = 0x871;
	fmacPipe pipe{};
	pipe.statusflag = 0x084;
	pipe.flagreg = 1 << REG_CLIP_FLAG;
	pipe.clipflag = 0x123;
	vu.CommitFMACFlags(pipe);
	assert(status == 0x871 && vu.VI[REG_CLIP_FLAG].UL == 0x123);
	pipe.flagreg = 1 << REG_MAC_FLAG;
	vu.CommitFMACFlags(pipe);
	assert(status == 0x974);
	pipe.flagreg |= 1 << REG_STATUS_FLAG;
	vu.CommitFMACFlags(pipe);
	assert(status == 0xb4);
}

static void CheckLiveTuning()
{
	using namespace CalizaTune;
	for (const char* serial : {"SLUS-21148", "SLES-52993", "SLED-53066"})
		assert(NeedsAccurateReadbacks(serial));
	assert(!NeedsAccurateReadbacks("SLUS-21389"));
	ReadbackStreak waits;
	for (int i = 0; i < 10; ++i)
	{
		assert(!waits.Sample(false, 65, 30, 90, 450)); // disabled
		assert(!waits.Sample(true, 65, 60, 60, 320)); // one wait per frame
		assert(!waits.Sample(true, 65, 30, 15, 12)); // only 1.2% of a second
	}
	for (int i = 1; i <= 5; ++i)
		assert(waits.Sample(true, 77, 45, 90, 440) == (i == 5 ? 2 : 0));
	assert(!waits.Sample(true, 100, 60, 95, 450));
	for (int i = 1; i <= 3; ++i)
		assert(waits.Sample(true, 50, 30, 15, 225) == (i == 3 ? 1 : 0));

	Window pal, ntsc, stalled, limited, turbo;
	for (unsigned i = 0; i < Window::Samples; ++i)
	{
		assert(!pal.Passes());
		assert(pal.Add(12 + i % 2, 0.25, 50));
		assert(ntsc.Add(15, 0.25, 59.94f));
		assert(limited.Add(7 + (i % 8 == 0), 0.25, 50));
		assert(turbo.Add(30, 0.25, 60));
		if (i != 7)
			assert(stalled.Add(15, 0.25, 60));
	}
	assert(pal.Passes() && ntsc.Passes());
	assert(!stalled.Add(0, 0.25, 60) && !stalled.Passes());
	assert(!limited.Passes() && !turbo.Passes());
}

int main(int argc, char** argv)
{
	CheckLiveTuning();
	CheckDrive();
	CheckDiscIdentity(argc > 1 ? argv[1] : "bin/resources/GameIndex.yaml");
	CheckKeys();
	CheckFlags();
	std::puts("Disc timing, SPU2 register readback, VU flags and live tuning: PASS");
}
