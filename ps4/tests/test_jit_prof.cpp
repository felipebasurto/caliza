// Host test for lock-free/signal-safe JIT block ownership & hotfuncs.bin dump (ps4_jit_prof).

#include "ps4/ps4_jit_prof.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace
{

struct HfncHeader
{
	uint32_t magic;
	uint32_t guest;
	uint32_t guest_size;
	uint32_t x86_size;
	uint32_t samples;
	uint64_t host;
};

static uint64_t read_u64_le(const uint8_t* p)
{
	uint64_t v = 0;
	std::memcpy(&v, p, sizeof(v));
	return v;
}

static uint32_t read_u32_le(const uint8_t* p)
{
	uint32_t v = 0;
	std::memcpy(&v, p, sizeof(v));
	return v;
}

} // namespace

int main()
{
	// Allocate host-side fake EE and VU1 JIT buffers.
	std::vector<uint8_t> ee_code(64 * 1024, 0x90);
	std::vector<uint8_t> vu1_code(32 * 1024, 0xC3);
	const uint64_t ee_lo = reinterpret_cast<uint64_t>(ee_code.data());
	const uint64_t ee_hi = ee_lo + ee_code.size();
	const uint64_t vu1_lo = reinterpret_cast<uint64_t>(vu1_code.data());
	const uint64_t vu1_hi = vu1_lo + vu1_code.size();

	// Default state must stay disabled so normal runs avoid table allocation and per-block copies.
	assert(!OrbisJitProfIsEnabled());
	OrbisJitProfInit(OrbisJitKind::EE, ee_lo, ee_hi);
	OrbisJitProfInit(OrbisJitKind::VU1, vu1_lo, vu1_hi);
	OrbisJitProfAddBlock(OrbisJitKind::EE, ee_lo + 64, 48, 0x00101000u, nullptr, 0);
	{
		uint32_t g0 = 0;
		uint64_t h0 = 0;
		assert(ps4_jit_owner(ee_lo + 64, &g0, &h0) == 0);
	}

	OrbisJitProfSetEnabled(true);
	assert(OrbisJitProfIsEnabled());
	OrbisJitProfInit(OrbisJitKind::EE, ee_lo, ee_hi);
	OrbisJitProfInit(OrbisJitKind::VU1, vu1_lo, vu1_hi);

	// 1. Negative test before any blocks exist.
	uint32_t g = 0;
	uint64_t h = 0;
	assert(ps4_jit_owner(ee_lo + 16, &g, &h) == 0);
	assert(ps4_jit_owner(vu1_lo + 16, &g, &h) == 0);
	assert(ps4_jit_owner(0x1234, &g, &h) == 0);

	// 2. Add two EE blocks with a gap in between, then wipe the source guest buffer
	// to prove ps4_jit_dump_function never reads guest memory at dump time.
	uint32_t ee_guest1[4] = {0x27bdffe0u, 0xafbf001cu, 0x03e00008u, 0x00000000u};
	uint32_t ee_guest2[3] = {0x3c040010u, 0x24841234u, 0x00801021u};
	for (size_t i = 0; i < 48; i++)
		ee_code[64 + i] = static_cast<uint8_t>(0xA0 + i);
	for (size_t i = 0; i < 32; i++)
		ee_code[256 + i] = static_cast<uint8_t>(0x30 + i);

	OrbisJitProfAddBlock(OrbisJitKind::EE, ee_lo + 64, 48, 0x00101000u, ee_guest1, sizeof(ee_guest1));
	OrbisJitProfAddBlock(OrbisJitKind::EE, ee_lo + 256, 32, 0x00102000u, ee_guest2, sizeof(ee_guest2));
	std::memset(ee_guest1, 0xAA, sizeof(ee_guest1));
	std::memset(ee_guest2, 0xBB, sizeof(ee_guest2));

	// Lookup boundaries for EE blocks.
	assert(ps4_jit_owner(ee_lo + 63, &g, &h) == 0);
	assert(ps4_jit_owner(ee_lo + 64, &g, &h) == 1 && g == 0x00101000u && h == ee_lo + 64);
	assert(ps4_jit_owner(ee_lo + 111, &g, &h) == 1 && g == 0x00101000u && h == ee_lo + 64);
	assert(ps4_jit_owner(ee_lo + 112, &g, &h) == 0);
	assert(ps4_jit_owner(ee_lo + 270, &g, &h) == 1 && g == 0x00102000u && h == ee_lo + 256);

	// 3. Add a VU1 block whose microprogram wraps across 0x3FF8 -> 0x0000.
	std::vector<uint8_t> vu1_micro(0x4000, 0);
	for (uint32_t i = 0; i < 8; i++)
		vu1_micro[0x3FF8 + i] = static_cast<uint8_t>(0x10 + i);
	for (uint32_t i = 0; i < 8; i++)
		vu1_micro[i] = static_cast<uint8_t>(0x20 + i);
	for (size_t i = 0; i < 24; i++)
		vu1_code[128 + i] = static_cast<uint8_t>(0x50 + i);

	OrbisJitProfAddBlockWrapped(OrbisJitKind::VU1, vu1_lo + 128, 24, 0x40003FF8u,
	                            vu1_micro.data(), 0x3FFFu, 0x3FF8u, 16);
	std::memset(vu1_micro.data(), 0xFF, vu1_micro.size());

	assert(ps4_jit_owner(vu1_lo + 140, &g, &h) == 1 && g == 0x40003FF8u && h == vu1_lo + 128);

	// 4. Dump EE + VU1 blocks to hotfuncs.bin and verify binary layout.
	char tmppath[] = "/tmp/caliza-hotfuncs-XXXXXX";
	int fd = mkstemp(tmppath);
	assert(fd >= 0);
	ps4_jit_dump_function(fd, 0x00101000u, ee_lo + 64, 42);
	ps4_jit_dump_function(fd, 0x40003FF8u, vu1_lo + 128, 19);
	// Mismatched guest/host must be ignored (negative control).
	ps4_jit_dump_function(fd, 0x00102000u, ee_lo + 64, 7);
	close(fd);

	FILE* f = std::fopen(tmppath, "rb");
	assert(f != nullptr);
	std::fseek(f, 0, SEEK_END);
	const long fsz = std::ftell(f);
	std::fseek(f, 0, SEEK_SET);
	std::vector<uint8_t> bin(static_cast<size_t>(fsz));
	assert(std::fread(bin.data(), 1, bin.size(), f) == bin.size());
	std::fclose(f);
	unlink(tmppath);

	// Expect exact 2 records: (28 + 16 + 48) + (28 + 16 + 24) = 160 bytes.
	assert(bin.size() == 160);
	// Record 1 (EE)
	assert(read_u32_le(bin.data() + 0) == 0x434E4648u);
	assert(read_u32_le(bin.data() + 4) == 0x00101000u);
	assert(read_u32_le(bin.data() + 8) == 16u);
	assert(read_u32_le(bin.data() + 12) == 48u);
	assert(read_u32_le(bin.data() + 16) == 42u);
	assert(read_u64_le(bin.data() + 20) == ee_lo + 64);
	assert(read_u32_le(bin.data() + 28) == 0x27bdffe0u);
	assert(bin[28 + 16] == 0xA0 && bin[28 + 16 + 47] == 0xCF);

	// Record 2 (VU1 wrapped)
	const size_t r2 = 28 + 16 + 48;
	assert(read_u32_le(bin.data() + r2 + 0) == 0x434E4648u);
	assert(read_u32_le(bin.data() + r2 + 4) == 0x40003FF8u);
	assert(read_u32_le(bin.data() + r2 + 8) == 16u);
	assert(read_u32_le(bin.data() + r2 + 12) == 24u);
	assert(read_u32_le(bin.data() + r2 + 16) == 19u);
	assert(read_u64_le(bin.data() + r2 + 20) == vu1_lo + 128);
	for (uint32_t i = 0; i < 8; i++)
		assert(bin[r2 + 28 + i] == 0x10 + i);
	for (uint32_t i = 0; i < 8; i++)
		assert(bin[r2 + 28 + 8 + i] == 0x20 + i);
	assert(bin[r2 + 28 + 16] == 0x50 && bin[r2 + 28 + 16 + 23] == 0x67);

	// 5. Concurrent lock-free stress test across additions and resets.
	std::atomic<bool> stop{false};
	std::thread reader([&]() {
		while (!stop.load(std::memory_order_relaxed))
		{
			uint32_t rg = 0;
			uint64_t rh = 0;
			for (uint32_t off = 0; off < 8192; off += 32)
			{
				if (ps4_jit_owner(ee_lo + off, &rg, &rh))
				{
					assert(rh >= ee_lo && rh < ee_hi);
					assert((rg & 0xFFFF0000u) == 0x00200000u);
				}
			}
		}
	});

	for (int round = 0; round < 50; round++)
	{
		OrbisJitProfReset(OrbisJitKind::EE);
		uint32_t dummy[4] = {1, 2, 3, 4};
		for (uint32_t k = 0; k < 256; k++)
			OrbisJitProfAddBlock(OrbisJitKind::EE, ee_lo + k * 32, 24, 0x00200000u + k * 16, dummy, sizeof(dummy));
	}
	stop.store(true, std::memory_order_relaxed);
	reader.join();

	std::printf("test_jit_prof: PASS (EE + VU1 wrap + hotfuncs.bin + concurrent reset)\n");
	return 0;
}
