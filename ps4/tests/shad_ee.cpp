// SPDX-License-Identifier: GPL-3.0-or-later
// Private PS4 guest. Use the same EE interpreter and virtual memory as the port,
// with a bounded, straight-line test program instead of a BIOS or disc.
#include "Common.h"
#include "vtlb.h"
#include "Elfheader.h"
#include <orbis/libkernel.h>
#include <orbis/SystemService.h>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

extern "C" void orbis_ps4_load_system_modules();

namespace
{
constexpr u32 start = 0x10000, target = 0x40000;
constexpr unsigned side = 64, count = side * side;
alignas(4096) u32 code[(target - start) / 4];
alignas(4096) u32 pixels[count];
vtlb_private::VTLBVirtual pages[(target + sizeof(pixels)) / 4096];

constexpr unsigned words = 2 + count * 11;
static_assert(words <= sizeof(code) / sizeof(code[0]));

bool LoadTestElf()
{
	ElfObject elf;
	if (!elf.OpenFile("/app0/pattern.elf", false, nullptr) ||
		elf.GetSize() != 4096 + words * 4 || elf.GetHeader().e_phoff != sizeof(ELF_HEADER) ||
		elf.GetHeader().e_phnum != 1 || !elf.HasProgramHeaders() || elf.GetEntryPoint() != start ||
		elf.GetTextRange() != std::make_pair(start, words * 4) || elf.GetCRC() != 0x7ef7047du)
		return false;
	ELF_PHR ph;
	std::memcpy(&ph, elf.GetData().data() + sizeof(ELF_HEADER), sizeof(ph));
	if (ph.p_type != 1 || ph.p_offset != 4096 || ph.p_filesz != words * 4)
		return false;
	std::memcpy(code, elf.GetData().data() + ph.p_offset, ph.p_filesz);
	std::printf("[caliza-ee] ELF entry=%08x words=%u crc=%08x\n", elf.GetEntryPoint(), words, elf.GetCRC());
	return true;
}
}

// --wrap=main is restricted to shad-test. Never start the console services.
extern "C" int __wrap_main()
{
	orbis_ps4_load_system_modules();
	std::puts("[caliza-ee] begin");
	std::fflush(stdout);
	Cpu = &intCpu;
	EmuConfig.Cpu.Recompiler.EnableFastmem = false;
	vtlb_private::vtlbdata.vmap = pages;
	vtlb_VMapBuffer(start, code, sizeof(code));
	vtlb_VMapBuffer(target, pixels, sizeof(pixels));
	if (!LoadTestElf())
		return 5;
	constexpr unsigned repeats = 32;
	for (unsigned sample = 0; sample < 6; ++sample)
	{
		std::memset(pixels, 0xff, sizeof(pixels));
		const auto begin = sceKernelGetProcessTime();
		for (unsigned rep = 0; rep < repeats; ++rep)
		{
			cpuRegs.pc = start;
			for (unsigned i = 0; i < words; ++i)
				intCpu.Step();
		}
		const auto us = sceKernelGetProcessTime() - begin;
		if (cpuRegs.pc != start + 4 * words || cpuRegs.GPR.r[8].UD[0] != count)
			return 1;
		for (unsigned i = 0; i < count; ++i)
		{
			const unsigned x = i % side, y = i / side;
			if (pixels[i] != ((x * 4) | (y << 10) | ((x ^ y) << 18)))
				return 2;
		}
		std::printf("[caliza-ee] sample=%u instructions=%u us=%llu\n", sample, words * repeats,
					static_cast<unsigned long long>(us));
		std::fflush(stdout);
	}
	mkdir("/data/caliza", 0755);
	FILE* out = std::fopen("/data/caliza/ee.rgba", "wb");
	if (!out)
		return 3;
	const auto n = std::fwrite(pixels, 1, sizeof(pixels), out);
	if (std::fclose(out) || n != sizeof(pixels))
		return 4;
	std::puts("[caliza-ee] complete");
	std::fflush(stdout);
	sceSystemServiceLoadExec("exit", nullptr);
	return 0;
}
