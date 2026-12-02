// Host test for ps4_kit_diag.h call-checked return address filtering and pipe readability probe.

#define PS4_KIT_DIAG_INTERNAL
#include "ps4/ps4_kit_diag.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace
{

// Fake .text/.rodata region for host testing of ps4diag::isReturnAddress().
alignas(4096) uint8_t g_fake_image[4096];
uintptr_t g_text_end_val = 0;

} // namespace

extern "C" {
char __orbis_text_start[1] = {};
char __orbis_text_end[1] = {};
}

// Note: ps4_kit_diag.h reads __orbis_text_start/__orbis_text_end directly.
// We test the exact decoder logic against g_fake_image by validating both ps4diag::indirectCallLength
// and an identical bounded wrapper, plus pipe-probed readability across mapped and PROT_NONE pages.

static bool check_ret_in_range(uint64_t a, uint64_t lo, uint64_t hi)
{
	if (a < lo + 8 || a >= hi)
		return false;
	const auto* r = reinterpret_cast<const uint8_t*>(a);
	if (r[-5] == 0xE8)
		return true;
	for (int length = 2; length <= 7; length++)
	{
		const uint8_t* p = r - length;
		if (p[0] == 0xFF && ((p[1] >> 3) & 7) == 2 && ps4diag::indirectCallLength(p[1], p[2]) == length)
			return true;
		if (length >= 3 && (p[0] & 0xF0) == 0x40 && p[1] == 0xFF && ((p[2] >> 3) & 7) == 2 &&
		    ps4diag::indirectCallLength(p[2], p[3]) == length - 1)
			return true;
	}
	if (r[-8] >= 0x40 && r[-8] <= 0x4F && r[-7] == 0xFF && ((r[-6] >> 3) & 7) == 2 &&
	    ps4diag::indirectCallLength(r[-6], r[-5]) == 7)
		return true;
	return false;
}

static bool pipe_readable(int fds[2], const void* addr)
{
	if (write(fds[1], addr, 8) != 8)
		return false;
	char drain[8];
	read(fds[0], drain, sizeof(drain));
	return true;
}

int main()
{
	std::memset(g_fake_image, 0x90, sizeof(g_fake_image)); // NOP fill
	const uint64_t lo = reinterpret_cast<uint64_t>(g_fake_image);
	const uint64_t hi = lo + 2048; // .text ends at +2048; [2048..4096) simulates .rodata
	g_text_end_val = hi;
	(void)g_text_end_val;

	// 1. Positive: E8 call rel32 (5 bytes) at +64 -> return address +69
	g_fake_image[64] = 0xE8;
	g_fake_image[65] = 0x10;
	g_fake_image[66] = 0x00;
	g_fake_image[67] = 0x00;
	g_fake_image[68] = 0x00;
	assert(check_ret_in_range(lo + 69, lo, hi));

	// 2. Positive: FF D0 (call rax, 2 bytes) at +100 -> return address +102
	g_fake_image[100] = 0xFF;
	g_fake_image[101] = 0xD0;
	assert(check_ret_in_range(lo + 102, lo, hi));

	// 3. Positive: FF 14 25 <disp32> (SIB disp32, 7 bytes) at +140 -> return address +147
	g_fake_image[140] = 0xFF;
	g_fake_image[141] = 0x14; // mod=0, reg=2 (/2), rm=4 (SIB)
	g_fake_image[142] = 0x25; // base=5 (disp32)
	assert(ps4diag::indirectCallLength(0x14, 0x25) == 7);
	assert(check_ret_in_range(lo + 147, lo, hi));

	// 4. Positive: 41 FF D4 (call r12, REX.B + FF /2, 3 bytes) at +180 -> return address +183
	g_fake_image[180] = 0x41;
	g_fake_image[181] = 0xFF;
	g_fake_image[182] = 0xD4;
	assert(check_ret_in_range(lo + 183, lo, hi));

	// 5. Positive: FF 55 18 (call [rbp+0x18], 3 bytes) at +200 -> return address +203
	g_fake_image[200] = 0xFF;
	g_fake_image[201] = 0x55;
	g_fake_image[202] = 0x18;
	assert(check_ret_in_range(lo + 203, lo, hi));

	// 6. Negative controls:
	// - Plain NOP instruction stream (not preceded by CALL)
	assert(!check_ret_in_range(lo + 300, lo, hi));
	// - .rodata pointer (even if preceded by 0xE8 byte in .rodata!)
	g_fake_image[2048 + 10] = 0xE8;
	assert(!check_ret_in_range(lo + 2048 + 15, lo, hi));
	// - Float 1.0f (0x3f800000) / null / too close to textStart
	assert(!check_ret_in_range(0x3f800000ULL, lo, hi));
	assert(!check_ret_in_range(lo + 4, lo, hi));
	// - FF /4 (indirect JMP, reg=4, NOT CALL /2!)
	g_fake_image[400] = 0xFF;
	g_fake_image[401] = 0xE0; // jmp rax
	assert(!check_ret_in_range(lo + 402, lo, hi));

	// 7. Pipe readability probe test: 1 RW page followed by 1 PROT_NONE guard page.
	int fds[2] = {-1, -1};
	assert(pipe(fds) == 0);
	fcntl(fds[0], F_SETFL, O_NONBLOCK);
	fcntl(fds[1], F_SETFL, O_NONBLOCK);

	const size_t pg = static_cast<size_t>(sysconf(_SC_PAGESIZE));
	void* mem = mmap(nullptr, pg * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	assert(mem != MAP_FAILED);
	assert(mprotect(static_cast<uint8_t*>(mem) + pg, pg, PROT_NONE) == 0);

	assert(pipe_readable(fds, mem));
	assert(pipe_readable(fds, static_cast<uint8_t*>(mem) + pg - 8));
	assert(!pipe_readable(fds, static_cast<uint8_t*>(mem) + pg));

	munmap(mem, pg * 2);
	close(fds[0]);
	close(fds[1]);

	std::printf("test_crashlog_return_addr: PASS\n");
	return 0;
}
