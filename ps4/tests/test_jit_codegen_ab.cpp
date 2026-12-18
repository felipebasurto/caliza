// Host A/B benchmark and equivalence harness for PCSX2 x86Emitter JIT codegen (Ronda 10).
// Measures exact x86-64 code bytes, instruction counts per iteration, encoding checks, and
// (when running on x86_64 / Rosetta 2) executes synthesized JIT blocks to prove register/memory equivalence.

#include "common/emitter/x86emitter.h"
#include "common/emitter/internal.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Minimal stubs for standalone common/emitter linkage.
#include "common/Console.h"
ConsoleLogWriter<LOGLEVEL_INFO> Console;
namespace Log
{
void Write(LOGLEVEL, ConsoleColors, std::string_view) {}
void Write(LOGLEVEL, ConsoleColors, const char*, ...) {}
void Writev(LOGLEVEL, ConsoleColors, const char*, va_list) {}
void WriteFmt(LOGLEVEL, ConsoleColors, fmt::string_view, fmt::format_args) {}
} // namespace Log

bool pxAssertMsgImpl(const char* file, int line, const char* func, const char* msg)
{
	std::fprintf(stderr, "ASSERT %s:%d (%s): %s\n", file, line, func, msg ? msg : "");
	return true;
}
void pxOnAssertFail(const char* file, int line, const char* func, const char* msg)
{
	pxAssertMsgImpl(file, line, func, msg);
	std::abort();
}

namespace
{

using namespace x86Emitter;

struct alignas(16) EETestState
{
	int64_t gpr_s0;
	uint64_t cycle;
	uint64_t nextEventCycle;
	uint32_t pc;
	uint32_t exit_reason;
	uint32_t mem[16];
};

struct alignas(16) VUTestState
{
	int32_t cycles;
	uint32_t exited;
	uint32_t mac_flags;
	uint32_t status_flags;
	uint32_t dummy_lp[24];
};

struct CodeRegion
{
	uint8_t* ptr = nullptr;
	size_t size = 0;

	bool init(size_t bytes)
	{
		size = bytes;
#if defined(__APPLE__) && defined(__x86_64__)
		void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
#elif defined(__APPLE__)
		void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
#else
		void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
#endif
		if (p == MAP_FAILED)
			return false;
		ptr = static_cast<uint8_t*>(p);
		return true;
	}

	~CodeRegion()
	{
		if (ptr)
			munmap(ptr, size);
	}
};

static uint64_t helper_add_mul(uint32_t a, uint32_t b)
{
	return static_cast<uint64_t>(a) * 3ull + static_cast<uint64_t>(b) + 7ull;
}

// Emits a real EE loop block modeled on iR5900Branch (recBLTZ/recBGTZ + iBranchTest):
// - Loops while rbx >= 0: mem[idx] += rbx; rbx--; cycle += 8; if (cycle < nextEventCycle) loop else exit.
// - When rbx < 0 (via Jcc): takes exit branch.
// Variant A: Baseline (xCMP r64, 0 + JL32)
// Variant B: Ronda 10 (xTEST r64, r64 + JL8)
static size_t emit_ee_loop(uint8_t* buf, EETestState* state, bool optimized)
{
	xSetTextPtr(nullptr);
	xSetPtr(buf);

	// Function ABI: uint64_t fn(EETestState* s -> rdi)
	xPUSH(rbx);
	xMOV(rbx, ptr64[rdi + offsetof(EETestState, gpr_s0)]);
	xMOV(rcx, rdi); // state ptr in rcx

	u8* loop_top = xGetPtr();

	// If (rbx < 0) fall through to exit_reason=1; if (rbx >= 0) jump over exit_reason=1 into loop body
	// (mirrors recBLTZ with swapped delay slot).
	if (optimized)
		xTEST(rbx, rbx);
	else
		xCMP(rbx, 0);

	u8* j8 = nullptr;
	u32* j32 = nullptr;
	if (optimized)
		j8 = JGE8(0);
	else
		j32 = JGE32(0);

	// Taken path (rbx < 0 in recBLTZ, or here: exit path modeled as SetBranchImm)
	// Wait: to mirror recBLTZ, branch-taken goes to negative_exit, while fallthrough continues loop:
	xMOV(ptr32[rcx + offsetof(EETestState, pc)], 0x00100100u);
	xMOV(ptr32[rcx + offsetof(EETestState, exit_reason)], 1u);
	xJMP((void*)0); // placeholder, patched below
	u32* to_ret_neg = reinterpret_cast<u32*>(xGetPtr()) - 1;

	if (optimized)
		x86SetJ8(j8);
	else
		x86SetJ32(j32);

	// Loop body (fallthrough when rbx >= 0)
	xMOV(eax, ebx);
	xAND(eax, 15);
	xADD(ptr32[(rax * 4) + rcx + offsetof(EETestState, mem)], ebx);
	xSUB(rbx, 1);

	// iBranchTest pattern:
	xMOV(rax, ptr64[rcx + offsetof(EETestState, cycle)]);
	xADD(rax, 8);
	xMOV(ptr64[rcx + offsetof(EETestState, cycle)], rax);
	xSUB(rax, ptr64[rcx + offsetof(EETestState, nextEventCycle)]);
	xJS(loop_top);

	// Event exit
	xMOV(ptr32[rcx + offsetof(EETestState, pc)], 0x00100200u);
	xMOV(ptr32[rcx + offsetof(EETestState, exit_reason)], 2u);

	u8* epilogue = xGetPtr();
	*to_ret_neg = static_cast<u32>(epilogue - reinterpret_cast<u8*>(to_ret_neg + 1));

	xMOV(ptr64[rcx + offsetof(EETestState, gpr_s0)], rbx);
	xMOV(rax, ptr64[rcx + offsetof(EETestState, cycle)]);
	xPOP(rbx);
	xRET();

	return static_cast<size_t>(xGetPtr() - buf);
}

// Emits a real VU1 loop modeled on mVUtestCycles + mVU_Upper/mVU_Branch short forward jumps:
// Variant A: Baseline (xMOV eax, [cycles]; xSUB eax, 1; xForwardJNS32; ...; xForwardJump32)
// Variant B: Ronda 10 (xCMP [cycles], 1; xForwardJGE32; ...; xForwardJump8)
static size_t emit_vu_loop(uint8_t* buf, bool optimized)
{
	xSetTextPtr(nullptr);
	xSetPtr(buf);

	// ABI: void fn(VUTestState* vu -> rdi, uint32_t overflow_mask -> esi)
	u8* loop_top = xGetPtr();

	if (optimized)
	{
		xCMP(ptr32[rdi + offsetof(VUTestState, cycles)], 1);
		xForwardJGE32 skip;
		xMOV(ptr32[rdi + offsetof(VUTestState, exited)], 1u);
		xRET();
		skip.SetTarget();
	}
	else
	{
		xMOV(eax, ptr32[rdi + offsetof(VUTestState, cycles)]);
		xSUB(eax, 1);
		xForwardJNS32 skip;
		xMOV(ptr32[rdi + offsetof(VUTestState, exited)], 1u);
		xRET();
		skip.SetTarget();
	}

	xSUB(ptr32[rdi + offsetof(VUTestState, cycles)], 4);

	// mVU_Upper overflow flag pattern (mVU_Upper.inl:89)
	xTEST(esi, 1);
	if (optimized)
	{
		xForwardJump8 oJMP(Jcc_Zero);
		xOR(ptr32[rdi + offsetof(VUTestState, status_flags)], 0x820000u);
		xSHL(esi, 12);
		xOR(ptr32[rdi + offsetof(VUTestState, mac_flags)], esi);
		xSHR(esi, 12);
		oJMP.SetTarget();
	}
	else
	{
		xForwardJump32 oJMP(Jcc_Zero);
		xOR(ptr32[rdi + offsetof(VUTestState, status_flags)], 0x820000u);
		xSHL(esi, 12);
		xOR(ptr32[rdi + offsetof(VUTestState, mac_flags)], esi);
		xSHR(esi, 12);
		oJMP.SetTarget();
	}

	// Short backward branch back to loop_top
	xJMP(loop_top);

	return static_cast<size_t>(xGetPtr() - buf);
}

// Negative control: a non-swapped branch with a large (>130 B) delay slot MUST use Jcc32 and still execute identically.
static size_t emit_negative_long_branch(uint8_t* buf)
{
	xSetTextPtr(nullptr);
	xSetPtr(buf);

	// uint64_t fn(uint64_t x -> rdi)
	xCMP(rdi, 0);
	u32* j32 = JE32(0);
	// Emit > 130 bytes of body
	xMOV(rax, rdi);
	for (int i = 0; i < 40; i++)
		xADD(rax, 3); // 4 bytes each = 160 bytes
	xRET();
	x86SetJ32(j32);
	xMOV(rax, 999);
	xRET();

	return static_cast<size_t>(xGetPtr() - buf);
}

} // namespace

#include "pcsx2/x86/IOPStore.h"
#include "ee_integer_test.inl"

static void testIOPStoreValues()
{
	CodeRegion code;
	if (!code.init(4096))
		std::abort();
	xSetPtr(code.ptr);
	xSetTextPtr(nullptr);
	for (int reg : {-1, 5, 6, 8, 15})
	{
		for (int bits : {8, 16, 32})
		{
			auto entry = reinterpret_cast<u32 (*)()>(xGetPtr());
			constexpr u32 value = 0x98765432;
			auto* data = reinterpret_cast<u32*>(code.ptr + 4080);
			*data = value;
			if (reg >= 0)
			{
				xPUSH(xRegister64(reg));
				xMOV(xRegister32(reg), value);
			}
			xMOV(eax, 0xabcdef00);
			R3000A::Dynarec::EmitStoreValue(bits, reg, data);
			xMOV(eax, arg2regd);
			if (reg >= 0)
				xPOP(xRegister64(reg));
			xRET();
#ifdef __x86_64__
			assert(entry() == (value & (0xffffffffu >> (32 - bits))));
#else
			(void)entry;
#endif
		}
	}
}

#include "ee_guard_test.inl"
#include "bench_ee_integer.inl"

int main(int argc, char** argv)
{
	testIntegerEmitter();
	testIOPStoreValues();
	testBlockGuards();
#ifdef __x86_64__
	if (argc >= 2 && std::strcmp(argv[1], "--ee-bench") == 0)
	{
		benchInteger(argc == 3 ? argv[2] : nullptr);
		return 0;
	}
#endif
	CodeRegion region;
	if (!region.init(64 * 1024))
		std::abort();

	uint8_t* ee_a_buf = region.ptr;
	uint8_t* ee_b_buf = region.ptr + 4096;
	uint8_t* vu_a_buf = region.ptr + 8192;
	uint8_t* vu_b_buf = region.ptr + 12288;
	uint8_t* neg_buf = region.ptr + 16384;
	uint8_t* fc_buf = region.ptr + 20480;

	EETestState dummy_state{};
	const size_t ee_a_bytes = emit_ee_loop(ee_a_buf, &dummy_state, false);
	const size_t ee_b_bytes = emit_ee_loop(ee_b_buf, &dummy_state, true);
	const size_t vu_a_bytes = emit_vu_loop(vu_a_buf, false);
	const size_t vu_b_bytes = emit_vu_loop(vu_b_buf, true);
	const size_t neg_bytes = emit_negative_long_branch(neg_buf);

	// EE loop: xCMP rbx,0 (4B) -> xTEST rbx,rbx (3B) = -1B; JGE32 (6B) -> JGE8 (2B) = -4B => -5 bytes!
	assert(ee_a_bytes - ee_b_bytes == 5);
	// VU loop: xMOV+xSUB (5B) -> xCMP [rdi],1 (3B) = -2B; xForwardJump32 (6B) -> xForwardJump8 (2B) = -4B => -6 bytes, -1 hot insn!
	assert(vu_a_bytes - vu_b_bytes == 6);
	assert(neg_bytes > 160);

	// Check xFastCall near vs far (>2 GiB) encoding.
	xSetPtr(fc_buf);
	xFastCall(reinterpret_cast<const void*>(&helper_add_mul), edi, esi);
	xRET();
	const size_t fc_near_bytes = static_cast<size_t>(xGetPtr() - fc_buf);
	// Far target test (> 8 GiB away from fc_buf, with high 32 bits non-zero):
	const uintptr_t far_addr = reinterpret_cast<uintptr_t>(fc_buf) + 0x200000000ULL;
	uint8_t* fc_far_buf = fc_buf + 64;
	xSetPtr(fc_far_buf);
	xFastCall(reinterpret_cast<const void*>(far_addr), edi, esi);
	const size_t fc_far_bytes = static_cast<size_t>(xGetPtr() - fc_far_buf);
	// Expect movabs rax, imm64 (10 bytes: 48 B8 <8B>) + call rax (2 bytes: FF D0) = 12 bytes
	assert(fc_far_bytes == 12);
	assert(fc_far_buf[0] == 0x48 && fc_far_buf[1] == 0xB8);
	assert(fc_far_buf[10] == 0xFF && fc_far_buf[11] == 0xD0);

	std::printf("codegen sizes: ee_loop A=%zu B=%zu (-%zu B) | vu_loop A=%zu B=%zu (-%zu B, -1 hot insn) | xFastCall near=%zu B far=%zu B\n",
		ee_a_bytes, ee_b_bytes, ee_a_bytes - ee_b_bytes,
		vu_a_bytes, vu_b_bytes, vu_a_bytes - vu_b_bytes,
		fc_near_bytes, fc_far_bytes);

#if defined(__x86_64__)
	using EEFn = uint64_t (*)(EETestState*);
	using VUFn = void (*)(VUTestState*, uint32_t);
	using NegFn = uint64_t (*)(uint64_t);
	using FastFn = uint64_t (*)(uint32_t, uint32_t);

	EEFn fn_ee_a = reinterpret_cast<EEFn>(ee_a_buf);
	EEFn fn_ee_b = reinterpret_cast<EEFn>(ee_b_buf);
	VUFn fn_vu_a = reinterpret_cast<VUFn>(vu_a_buf);
	VUFn fn_vu_b = reinterpret_cast<VUFn>(vu_b_buf);
	NegFn fn_neg = reinterpret_cast<NegFn>(neg_buf);
	FastFn fn_fc = reinterpret_cast<FastFn>(fc_buf);

	// 1. Exact equivalence across edge cases + 2000 random EE states.
	const int64_t edge_s0[] = {-1, INT64_MIN, -100, 0, 1, 2, 17, 255, INT64_MAX};
	for (int64_t s0 : edge_s0)
	{
		for (uint64_t limit : {0ULL, 8ULL, 64ULL, 10000ULL})
		{
			EETestState a{}, b{};
			a.gpr_s0 = b.gpr_s0 = s0;
			a.cycle = b.cycle = 0;
			a.nextEventCycle = b.nextEventCycle = limit;
			const uint64_t ra = fn_ee_a(&a);
			const uint64_t rb = fn_ee_b(&b);
			assert(ra == rb);
			assert(std::memcmp(&a, &b, sizeof(EETestState)) == 0);
		}
	}
	uint32_t rng = 0x12345678u;
	auto next_rng = [&]() -> uint32_t {
		rng = rng * 1664525u + 1013904223u;
		return rng;
	};
	for (int t = 0; t < 2000; t++)
	{
		EETestState a{}, b{};
		a.gpr_s0 = static_cast<int64_t>(next_rng() % 300) - 20;
		a.cycle = next_rng() % 50;
		a.nextEventCycle = a.cycle + (next_rng() % 1200);
		for (int i = 0; i < 16; i++)
			a.mem[i] = next_rng();
		b = a;
		assert(fn_ee_a(&a) == fn_ee_b(&b));
		assert(std::memcmp(&a, &b, sizeof(EETestState)) == 0);
	}

	// 2. Exact equivalence across VU1 test cases (cycles -10..200, flags 0..15).
	for (int32_t cyc = -10; cyc <= 200; cyc++)
	{
		for (uint32_t flg = 0; flg < 16; flg++)
		{
			VUTestState a{}, b{};
			a.cycles = b.cycles = cyc;
			fn_vu_a(&a, flg);
			fn_vu_b(&b, flg);
			assert(std::memcmp(&a, &b, sizeof(VUTestState)) == 0);
		}
	}

	// 3. Negative control & xFastCall execution.
	assert(fn_neg(0) == 999);
	assert(fn_neg(5) == 5 + 40 * 3);
	assert(fn_fc(11, 22) == helper_add_mul(11, 22));

	// 4. Interleaved A/B timing (5 rounds).
	std::vector<double> ee_a_ms, ee_b_ms, vu_a_ms, vu_b_ms;
	for (int r = 0; r < 5; r++)
	{
		for (int pass = 0; pass < 2; pass++)
		{
			const bool opt = ((r + pass) & 1) != 0;
			auto t0 = std::chrono::steady_clock::now();
			uint64_t sink = 0;
			for (int k = 0; k < 20000; k++)
			{
				EETestState s{};
				s.gpr_s0 = 120;
				s.nextEventCycle = 800;
				sink += (opt ? fn_ee_b(&s) : fn_ee_a(&s));
			}
			double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
			if (sink == 0)
				std::abort();
			(opt ? ee_b_ms : ee_a_ms).push_back(ms);
		}
		for (int pass = 0; pass < 2; pass++)
		{
			const bool opt = ((r + pass) & 1) != 0;
			auto t0 = std::chrono::steady_clock::now();
			uint32_t sink = 0;
			for (int k = 0; k < 40000; k++)
			{
				VUTestState v{};
				v.cycles = 400;
				(opt ? fn_vu_b : fn_vu_a)(&v, static_cast<uint32_t>(k & 1));
				sink += v.status_flags;
			}
			double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
			(void)sink;
			(opt ? vu_b_ms : vu_a_ms).push_back(ms);
		}
	}
	auto stats = [](std::vector<double> v) {
		std::sort(v.begin(), v.end());
		return std::pair<double, double>{v[v.size() / 2], v.back() - v.front()};
	};
	auto [eea_m, eea_s] = stats(ee_a_ms);
	auto [eeb_m, eeb_s] = stats(ee_b_ms);
	auto [vua_m, vua_s] = stats(vu_a_ms);
	auto [vub_m, vub_s] = stats(vu_b_ms);
	std::printf("x86_64 exec (Rosetta 2, 5 rounds): ee_loop A=%.3f ms (span %.3f) B=%.3f ms (span %.3f) | vu_loop A=%.3f ms (span %.3f) B=%.3f ms (span %.3f)\n",
		eea_m, eea_s, eeb_m, eeb_s, vua_m, vua_s, vub_m, vub_s);
#else
	std::printf("arm64 host: emitter encoding & byte-delta checks passed (x86_64 execution checked under -arch x86_64)\n");
#endif

	// Negative control: out-of-range (>127 B) short jumps must abort even under -DNDEBUG, never truncate.
	{
		auto expect_abort = [](auto fn) {
			std::fflush(stdout);
			std::fflush(stderr);
			const pid_t pid = fork();
			if (pid < 0)
				std::abort();
			if (pid == 0)
			{
				fn();
				_exit(0);
			}
			int status = 0;
			if (waitpid(pid, &status, 0) != pid)
				std::abort();
			if (!(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT))
				std::abort();
		};
		expect_abort([&]() {
			xSetPtr(region.ptr + 24576);
			u8* j8 = JZ8(0);
			for (int i = 0; i < 140; i++)
				xNOP();
			x86SetJ8(j8);
		});
		expect_abort([&]() {
			xSetPtr(region.ptr + 28672);
			xForwardJump8 jmp(Jcc_Zero);
			for (int i = 0; i < 140; i++)
				xNOP();
			jmp.SetTarget();
		});
	}

	// Verify 3-operand AVX clamped vminps + vmaxps + vmulps encoding (and x86_64 execution equivalence).
	{
		alignas(16) static const uint32_t kMaxVals[4] = {0x7f7fffff, 0x7f7fffff, 0x7f7fffff, 0x7f7fffff};
		alignas(16) static const uint32_t kMinVals[4] = {0xff7fffff, 0xff7fffff, 0xff7fffff, 0xff7fffff};
		uint8_t* avx_buf = region.ptr + 32768;
		uint8_t* sse_buf = region.ptr + 36864;

		x86Emitter::use_avx = true;
		xSetPtr(avx_buf);
		xMOVUPS(xmm1, ptr128[rdi]);
		xMOVUPS(xmm2, ptr128[rsi]);
		xMIN.PS(xmm0, xmm1, ptr128[kMaxVals]);
		xMAX.PS(xmm0, ptr128[kMinVals]);
		xMUL.PS(xmm0, xmm0, xmm2);
		xMOVUPS(ptr128[rdx], xmm0);
		xMOVUPS(ptr128[rcx], xmm1);
		xRET();
		const size_t avx_len = static_cast<size_t>(xGetPtr() - avx_buf);

		x86Emitter::use_avx = false;
		xSetPtr(sse_buf);
		xMOVUPS(xmm1, ptr128[rdi]);
		xMOVUPS(xmm2, ptr128[rsi]);
		xMOVAPS(xmm0, xmm1);
		xMIN.PS(xmm0, ptr128[kMaxVals]);
		xMAX.PS(xmm0, ptr128[kMinVals]);
		xMUL.PS(xmm0, xmm2);
		xMOVUPS(ptr128[rdx], xmm0);
		xMOVUPS(ptr128[rcx], xmm1);
		xRET();
		const size_t sse_len = static_cast<size_t>(xGetPtr() - sse_buf);
		if (avx_len == 0 || sse_len == 0)
			std::abort();
#if defined(__x86_64__)
		using VecFn = void (*)(const float*, const float*, float*, float*);
		auto f_avx = reinterpret_cast<VecFn>(avx_buf);
		auto f_sse = reinterpret_cast<VecFn>(sse_buf);
		const float test_vecs[][4] = {
			{INFINITY, -INFINITY, NAN, -0.0f},
			{3.4e38f, -3.4e38f, 1.5f, -2.25f},
			{0.0f, 1e-38f, -1e-38f, 42.0f},
		};
		for (const auto& a : test_vecs)
		{
			for (const auto& b : test_vecs)
			{
				float oa[4], sa[4], os[4], ss[4];
				f_avx(a, b, oa, sa);
				f_sse(a, b, os, ss);
				if (std::memcmp(oa, os, 16) != 0 || std::memcmp(sa, a, 16) != 0)
					std::abort();
			}
		}
#endif
	}

	// Verify [r13] and [r13 + rsi] encode disp8=0 (mod=01), not RIP-relative (mod=00 rm=5).
	{
		uint8_t* r13_buf = region.ptr + 40960;
		x86Emitter::use_avx = false;
		xSetPtr(r13_buf);
		xPUSH(r13);
		xMOV(r13, rdi);
		xMOV(eax, ptr32[r13]);
		xADD(eax, ptr32[r13 + rsi]);
		xPOP(r13);
		xRET();
		const size_t r13_len = static_cast<size_t>(xGetPtr() - r13_buf);
		if (r13_len < 12)
			std::abort();
#if defined(__x86_64__)
		using R13Fn = uint32_t (*)(const uint32_t*, int64_t);
		const uint32_t vals[4] = {0x11223344u, 0x55667788u, 0x99aabbccu, 0xddeeff00u};
		auto f_r13 = reinterpret_cast<R13Fn>(r13_buf);
		if (f_r13(vals, 8) != (vals[0] + vals[2]))
			std::abort();
#endif
	}

	// Verify AVX MIN_MAX_PS (3-op vpsrad + 4-op vblendvps) matches SSE2 bit-for-bit and emits fewer bytes.
	for (int is_min = 0; is_min < 2; is_min++)
	{
		uint8_t* avx_mm = region.ptr + (is_min ? 45056 : 49152);
		uint8_t* sse_mm = region.ptr + (is_min ? 53248 : 57344);
		const xRegisterSSE& c1 = is_min ? xmm3 : xmm2;
		const xRegisterSSE& c2 = is_min ? xmm2 : xmm3;

		x86Emitter::use_avx = true;
		xSetPtr(avx_mm);
		xMOVUPS(xmm0, ptr128[rdi]);
		xMOVUPS(xmm1, ptr128[rsi]);
		xPSRA.D(xmm2, xmm0, 31);
		xPSRL.D(xmm2, 1);
		xPXOR(xmm2, xmm0);
		xPSRA.D(xmm3, xmm1, 31);
		xPSRL.D(xmm3, 1);
		xPXOR(xmm3, xmm1);
		xPCMP.GTD(c1, c2);
		xBLEND.VPS(xmm0, xmm1, xmm0, c1);
		xMOVUPS(ptr128[rdx], xmm0);
		xRET();
		const size_t avx_len = static_cast<size_t>(xGetPtr() - avx_mm);

		x86Emitter::use_avx = false;
		xSetPtr(sse_mm);
		xMOVUPS(xmm0, ptr128[rdi]);
		xMOVUPS(xmm1, ptr128[rsi]);
		xMOVAPS(xmm2, xmm0);
		xPSRA.D(xmm2, 31);
		xPSRL.D(xmm2, 1);
		xPXOR(xmm2, xmm0);
		xMOVAPS(xmm3, xmm1);
		xPSRA.D(xmm3, 31);
		xPSRL.D(xmm3, 1);
		xPXOR(xmm3, xmm1);
		xPCMP.GTD(c1, c2);
		xPAND(xmm0, c1);
		xPANDN(c1, xmm1);
		xPOR(xmm0, c1);
		xMOVUPS(ptr128[rdx], xmm0);
		xRET();
		const size_t sse_len = static_cast<size_t>(xGetPtr() - sse_mm);
		if (!(avx_len < sse_len))
			std::abort();
#if defined(__x86_64__)
		using MMFn = void (*)(const uint32_t*, const uint32_t*, uint32_t*);
		auto f_avx = reinterpret_cast<MMFn>(avx_mm);
		auto f_sse = reinterpret_cast<MMFn>(sse_mm);
		const uint32_t patterns[][4] = {
			{0x00000000u, 0x80000000u, 0x3f800000u, 0xbf800000u},
			{0x7f7fffffu, 0xff7fffffu, 0x7f800000u, 0xff800000u},
			{0x7fc00001u, 0xffc00001u, 0x00000001u, 0x80000001u},
		};
		for (const auto& a : patterns)
		{
			for (const auto& b : patterns)
			{
				uint32_t oa[4], os[4];
				f_avx(a, b, oa);
				f_sse(a, b, os);
				if (std::memcmp(oa, os, 16) != 0)
					std::abort();
			}
		}
#endif
	}

	// Verify SSE4.1 INSERTPS/EXTRACTPS P/Q load/save round-trip (microVU_Execute.inl + microVU_Branch.inl).
	{
		uint8_t* pq_buf = region.ptr + 61440;
		x86Emitter::use_avx = true;
		xSetPtr(pq_buf);
		xMOVSSZX(xmm15, ptr32[rdi]);
		xINSERTPS(xmm15, ptr32[rdi + 4], (1 << 4));
		xINSERTPS(xmm15, ptr32[rdi + 8], (2 << 4));
		xINSERTPS(xmm15, ptr32[rdi + 12], (3 << 4));
		xEXTRACTPS(ptr32[rsi], xmm15, 1);
		xMOVSS(ptr32[rsi + 4], xmm15);
		xEXTRACTPS(ptr32[rsi + 8], xmm15, 3);
		xEXTRACTPS(ptr32[rsi + 12], xmm15, 2);
		xRET();
		if (static_cast<size_t>(xGetPtr() - pq_buf) == 0)
			std::abort();
#if defined(__x86_64__)
		using PQFn = void (*)(const uint32_t*, uint32_t*);
		const uint32_t in[4] = {0x11223344u, 0x55667788u, 0x99aabbccu, 0xddeeff00u};
		const uint32_t exp[4] = {0x55667788u, 0x11223344u, 0xddeeff00u, 0x99aabbccu};
		uint32_t out[4] = {};
		reinterpret_cast<PQFn>(pq_buf)(in, out);
		if (std::memcmp(out, exp, 16) != 0)
			std::abort();
#endif
	}

	std::printf("test_jit_codegen_ab: PASS\n");
	return 0;
}
