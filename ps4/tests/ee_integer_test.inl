// SPDX-License-Identifier: GPL-3.0-or-later
// Included by test_jit_codegen_ab.cpp to reuse its emitter and executable buffer.
#include "pcsx2/x86/EEInteger.h"
#include <array>
#include <random>

namespace
{
namespace Integer = R5900::Dynarec::Integer;

static void testRegisterDispatch()
{
	CodeRegion code;
	if (!code.init(4096))
		std::abort();
	xSetTextPtr(nullptr);
	xSetPtr(code.ptr);
	std::vector<uptr> lut(65536);
	std::array<uptr, 4> targets{};
	const u32 pcs[] = {0, 0x10004, 0x80000008, 0xfffffffc};
	for (unsigned i = 0; i < targets.size(); ++i)
	{
		lut[pcs[i] >> 16] = reinterpret_cast<uptr>(&targets[i]) - uptr(pcs[i]) * (wordsize / 4);
		targets[i] = reinterpret_cast<uptr>(xGetPtr());
		xMOV(eax, i + 1);
		xRET();
	}

	// Simulate a register jump, a constant flush that clobbers RAX,
	// then the scheduler's sign test. Events must reload the changed PC.
	u8* entry = xGetPtr();
	xMOV(edx, edi);
	xMOV(ptr32[rsi], edx);
	xTEST(dl, 3);
	xForwardJNZ8 unaligned;
	xMOV64(rax, 0xabcdef0123456789ULL);
	xMOV(rax, ptr64[rsi + 8]);
	xADD(rax, 8);
	xMOV(ptr64[rsi + 8], rax);
	xSUB(rax, ptr64[rsi + 16]);
	xForwardJS8 direct;
	xMOV(ptr32[rsi], pcs[1]);
	xMOV(edx, ptr32[rsi]);
	direct.SetTarget();
	Integer::DispatchFromEDX(lut.data());
	unaligned.SetTarget();
	xMOV(eax, -1);
	xRET();
	assert(xGetPtr() - entry < 128); // Keep the mock exit within short branch range on encoding-only hosts.
#ifdef __x86_64__
	struct State { u32 pc, pad; u64 cycle, next; };
	auto jump = reinterpret_cast<int (*)(u64, State*)>(entry);
	for (int i = 0; i < 4; ++i)
	{
		State state{0, 0, 0, 16};
		const u64 pc = u64(pcs[i]) | 0xdeadbeef00000000ULL;
		assert(jump(pc, &state) == i + 1 && state.pc == pcs[i] && state.cycle == 8);
		assert(jump(pc, &state) == 2 && state.pc == pcs[1] && state.cycle == 16);
		assert(jump(pc | 1, &state) == -1 && state.pc == (pcs[i] | 1) && state.cycle == 16);
	}
#endif
}

static void testIntegerEmitter()
{
	testRegisterDispatch();
	assert(Integer::FoldDivide(-13, 5, true) == 0xfffffffdfffffffeULL);
	assert(Integer::FoldDivide(13, -5, true) == 0x00000003fffffffeULL);
	assert(Integer::FoldDivide(0x80000000u, ~0u, true) == 0x80000000ULL);
	assert(Integer::FoldDivide(7, 0, true) == 0x00000007ffffffffULL);
	CodeRegion code;
	if (!code.init(4 << 20))
		std::abort();
	xSetTextPtr(nullptr);
	xSetPtr(code.ptr);
	// IMUL immediate must emit 6B/69, without a 0F prefix or an extra byte.
	xMUL(edx, eax, 7);
	xMUL(edx, eax, 257);
	xLEA(eax, ptr[r12 + 1], true);
	const u8 expected[] = {0x6b, 0xd0, 7, 0x69, 0xd0, 1, 1, 0, 0, 0x41, 0x8d, 0x44, 0x24, 1};
	assert(xGetPtr() == code.ptr + sizeof(expected) && !std::memcmp(code.ptr, expected, sizeof(expected)));

	std::mt19937 rng(12345);
	const u32 edges[] = {0, 1, 2, 3, 5, 7, 10, 13, 31, 32, 63, 64, 127, 128, 255, 256,
		65535, 65536, 0x40000001, 0x7ffffffe, 0x7fffffff, 0x80000000, 0x80000001, 0xfffffffe, 0xffffffff};
	std::vector<u32> divisors(std::begin(edges), std::end(edges));
	for (unsigned i = 0; i < 32; ++i)
	{
		for (u32 delta : {~0u, 0u, 1u})
		{
			divisors.push_back((1u << i) + delta);
			divisors.push_back(0u - (1u << i) + delta);
		}
	}
	for (unsigned i = 0; i < 4096; ++i)
		divisors.push_back(rng());

	for (bool sign : {false, true})
	{
		for (u32 d : divisors)
		{
			u8* entry = xGetPtr();
			xMOV(eax, edi);
			Integer::DivideConstant(d, sign);
			xSHL(rdx, 32);
			xOR(rax, rdx);
			xRET();
			assert(xGetPtr() - entry <= 96);
#ifdef __x86_64__
			auto check = [&](u32 n) {
				const u64 actual = reinterpret_cast<u64 (*)(u32)>(entry)(n);
				if (actual != Integer::FoldDivide(n, d, sign))
				{
					std::fprintf(stderr, "DIV mismatch signed=%d n=%08x d=%08x\n", sign, n, d);
					std::abort();
				}
			};
			for (u32 n : edges)
				check(n);
			for (u32 n : {d, 0u - d, d * 3, d * 5, d * 127})
				for (u32 delta : {~0u, 0u, 1u})
					check(n + delta);
			for (unsigned i = 0; i < 256; ++i)
				check(rng());
#endif
		}
	}

	// All fastmem GPRs (including RSI on SysV), plus RBP with fastmem disabled.
	// R12 and R13 exercise the emitter's special base/index encodings.
	const int regs[] = {5, 6, 8, 9, 10, 11, 12, 13, 14, 15};
	for (int a : regs)
		for (int b : regs)
			for (int dst : regs)
			{
				auto test = [&](auto emit, auto reference) {
					u8* entry = xGetPtr();
					const xRegister64 src(a), other(b), out(dst);
					xPUSH(src);
					xPUSH(other);
					xPUSH(out);
					xMOV(rcx, rsi);
					xMOV(src, rdi);
					if (b != a)
						xMOV(other, rcx);
					emit(out, src, other);
					xMOV(rax, out);
					xPOP(out);
					xPOP(other);
					xPOP(src);
					xRET();
					assert(xGetPtr() - entry < 80);
#ifdef __x86_64__
					for (u64 x : {0ULL, 1ULL, 0x80000000ULL, 0x76543210fedcba98ULL, ~0ULL})
					{
						const u64 y = b == a ? x : (u64(rng()) << 32) | rng();
						const u64 value = reinterpret_cast<u64 (*)(u64, u64)>(entry)(x, y);
						assert(value == reference(x, y));
					}
#endif
				};
				test([](auto d, auto s, auto t) { Integer::AddRegisters(d, s, t); },
					[](u64 x, u64 y) { return x + y; });
				test([](auto d, auto s, auto t) {
					Integer::AddRegisters(xRegister32(d), xRegister32(s), xRegister32(t));
					xMOVSX(d, xRegister32(d));
				}, [](u64 x, u64 y) { return u64(s64(s32(x + y))); });
				if (a != b)
					continue;
				for (s32 imm : {INT32_MIN, -32768, -129, -128, -1, 0, 1, 127, 128, 32767, INT32_MAX})
				{
					test([&](auto d, auto s, auto) { Integer::AddImmediate(d, s, imm); },
						[&](u64 x, u64) { return x + imm; });
					test([&](auto d, auto s, auto) {
						Integer::AddImmediate(xRegister32(d), xRegister32(s), imm);
						xMOVSX(d, xRegister32(d));
					}, [&](u64 x, u64) { return u64(s64(s32(x + imm))); });
				}
				for (u32 mask : {1u, 0x7fu, 0xffu, 0x8000u, 0xffffu})
					test([&](auto d, auto s, auto) { Integer::MaskWord(xRegister32(d), xRegister32(s), mask); },
						[&](u64 x, u64) { return x & mask; });
			}
	assert(xGetPtr() <= code.ptr + code.size);
#ifdef __x86_64__
	std::printf("EE JIT execution passed, %zu divisions plus alias/width checks\n", divisors.size() * 2 * 296);
#else
	std::printf("EE JIT encoding passed (execute with an x86-64 build)\n");
#endif
}
}
