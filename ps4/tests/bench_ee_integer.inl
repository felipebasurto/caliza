// SPDX-License-Identifier: GPL-3.0-or-later
// Optional x86-64 microbenchmark. Block guards use guest words as data.
// No memory dereferences or control flow come from the input.
#ifdef __x86_64__
namespace
{
using Values = std::array<u64, 8>;
using Kernel = void (*)(u64*);

static void compareKernels(const char* label, Kernel before, Kernel after, size_t bytes_a, size_t bytes_b,
	const Values& start, const Values& expected, unsigned iterations)
{
	auto check = [&](Kernel fn) {
		Values result = start;
		fn(result.data());
		assert(result == expected);
	};
	check(before);
	check(after);
	std::array<double, 11> times[2]{};
	u64 witness = 0;
	for (int round = -1; round < 11; ++round)
	{
		for (int j = 0; j < 2; ++j)
		{
			const int k = (round + 1 + j) % 2;
			const auto fn = k ? after : before;
			Values values = start;
			const auto t = std::chrono::steady_clock::now();
			for (unsigned i = 0; i < iterations; ++i)
				fn(values.data());
			const auto elapsed = std::chrono::steady_clock::now() - t;
			u64 hash = 0;
			for (u64 v : values)
				hash = hash * 1099511628211ULL ^ v;
			if (round == -1 && j == 0)
				witness = hash;
			assert(hash == witness);
			if (round >= 0)
				times[k][round] = std::chrono::duration<double, std::milli>(elapsed).count();
		}
	}
	for (auto& row : times)
		std::sort(row.begin(), row.end());
	std::printf("%s bytes %zu -> %zu, ms median [min,max] %.3f [%.3f,%.3f] -> %.3f [%.3f,%.3f], hash %016" PRIx64 "\n",
		label, bytes_a, bytes_b, times[0][5], times[0][0], times[0][10], times[1][5], times[1][0], times[1][10], witness);
}

static void benchInteger(const char* path)
{
	CodeRegion code;
	if (!code.init(4 << 20))
		std::abort();
	xSetPtr(code.ptr);
	xSetTextPtr(nullptr);
	const Values start = {0x1234567887654321ULL, ~0ULL, 3, 5, 0x80000000, 0xffff, 0, 0x7fffffff};
	Values expected;
	auto emit = [&](auto body) {
		xAlignPtr(64);
		u8* entry = xGetPtr();
		expected = start;
		for (int i = 12; i <= 15; ++i)
			xPUSH(xRegister64(i));
		for (int i = 0; i < 8; ++i)
			xMOV(xRegister64(i + 8), ptr64[rdi + i * 8]);
		body();
		for (int i = 0; i < 8; ++i)
			xMOV(ptr64[rdi + i * 8], xRegister64(i + 8));
		for (int i = 15; i >= 12; --i)
			xPOP(xRegister64(i));
		xRET();
		assert(xGetPtr() < code.ptr + code.size);
		return std::pair{reinterpret_cast<Kernel>(entry), size_t(xGetPtr() - entry)};
	};

	// Preserve the static order, immediates and operation mix. Map register
	// numbers modulo eight to keep the simulated values in allocator GPRs.
	std::vector<u32> words;
	if (path)
	{
		FILE* input = std::fopen(path, "rb");
		if (!input)
			std::abort();
		u32 word;
		while (words.size() < 1000000 && std::fread(&word, sizeof(word), 1, input))
			words.push_back(word);
		std::fclose(input);
	}
	else
	{
		std::mt19937 random(17);
		for (int i = 0; i < 16384; ++i)
		{
			const u32 op[] = {9, 9, 12, 25, 49, 57, 0, 0};
			words.push_back((op[i % 8] << 26) | (random() & 0x03ffffffu));
		}
	}

	if (words.size() >= 128)
	{
		benchGuards(words, false);
		// testBlockGuards already executed both encodings.
		benchGuards(words, true);
		xSetPtr(code.ptr);
	}

	for (bool address : {false, true})
	{
		auto mix = [&](bool fast) {
			unsigned count = 0;
			for (u32 word : words)
			{
				const u32 op = word >> 26, fn = word & 63;
				const int s = (word >> 21) & 7, t = (word >> 16) & 7, d = (word >> 11) & 7;
				const int imm = s16(word);
				const xRegister32 rs(8 + s), rt(8 + t), rd(8 + d);
				if (address)
				{
					if (op != 49 && op != 57 && op != 30 && op != 54 && op != 62)
						continue;
					if (fast)
						Integer::AddImmediate(eax, rs, imm);
					else
					{
						xMOV(eax, rs);
						if (imm)
							xADD(eax, imm);
					}
					const bool quad = op != 49 && op != 57;
					if (quad)
						xAND(eax, -16);
					xXOR(rt, eax); // consume the computed address without accessing it
					expected[t] = u32(expected[t]) ^ (u32(expected[s] + imm) & (quad ? ~15u : ~0u));
				}
				else if (op == 9 || op == 25)
				{
					if (op == 9)
					{
						if (fast)
							Integer::AddImmediate(rt, rs, imm);
						else
						{
							xMOV(rt, rs);
							xADD(rt, imm);
						}
						xMOVSX(xRegister64(rt), rt);
						expected[t] = s64(s32(expected[s] + imm));
					}
					else
					{
						if (fast)
							Integer::AddImmediate(xRegister64(rt), xRegister64(rs), imm);
						else
						{
							xMOV(xRegister64(rt), xRegister64(rs));
							xADD(xRegister64(rt), imm);
						}
						expected[t] = expected[s] + imm;
					}
				}
				else if (op == 0 && (fn == 33 || fn == 45))
				{
					auto add = [&](auto dest, auto a, auto b) {
						if (fast)
							Integer::AddRegisters(dest, a, b);
						else
						{
							xMOV(dest, dest == b ? b : a);
							xADD(dest, dest == b ? a : b);
						}
					};
					if (fn == 33)
					{
						add(rd, rs, rt);
						xMOVSX(xRegister64(rd), rd);
						expected[d] = s64(s32(expected[s] + expected[t]));
					}
					else
					{
						add(xRegister64(rd), xRegister64(rs), xRegister64(rt));
						expected[d] = expected[s] + expected[t];
					}
				}
				else if (op == 12 && imm)
				{
					if (fast)
						Integer::MaskWord(rt, rs, u16(imm));
					else
					{
						xMOV(xRegister64(rt), xRegister64(rs));
						xAND(xRegister64(rt), u16(imm));
					}
					expected[t] = expected[s] & u16(imm);
				}
				else
					continue;
				if (++count == 8192)
					break;
			}
			assert(count);
		};
		const auto a = emit([&] { mix(false); });
		const auto b = emit([&] { mix(true); });
		compareKernels(address ? "address" : "integer", a.first, b.first, a.second, b.second, start, expected, 32768);
	}

	for (bool sign : {false, true})
	{
		auto divisions = [&](bool fast) {
			const u32 divisors[] = {2, 3, 7, 10, 64, 1000, 65535, 0x80000001u};
			for (int i = 0; i < 256; ++i)
			{
				const u32 d = divisors[i & 7];
				const xRegister32 reg(8 + (i & 7));
				xMOV(eax, reg);
				if (fast)
					Integer::DivideConstant(d, sign);
				else
				{
					// Previous recDIVsuper including both exceptional cases.
					xMOV(ecx, d);
					u8* overflow = nullptr;
					if (sign)
					{
						xCMP(eax, 0x80000000);
						u8* normal = JNE8(0);
						xCMP(ecx, -1);
						u8* safe = JNE8(0);
						xXOR(edx, edx);
						overflow = JMP8(0);
						x86SetJ8(normal);
						x86SetJ8(safe);
					}
					xCMP(ecx, 0);
					u8* nonzero = JNE8(0);
					xMOV(edx, eax);
					if (sign)
					{
						xSAR(eax, 31);
						xSHL(eax, 1);
						xNOT(eax);
					}
					else
						xMOV(eax, -1);
					u8* done = JMP8(0);
					x86SetJ8(nonzero);
					if (sign)
					{
						xCDQ();
						xDIV(ecx);
						x86SetJ8(overflow);
					}
					else
					{
						xXOR(edx, edx);
						xUDIV(ecx);
					}
					x86SetJ8(done);
				}
				xXOR(eax, edx);
				xADD(eax, 0x9e3779b9);
				xMOV(reg, eax);
				const u64 qr = Integer::FoldDivide(u32(expected[i & 7]), d, sign);
				expected[i & 7] = u32((qr ^ (qr >> 32)) + 0x9e3779b9);
			}
		};
		const auto a = emit([&] { divisions(false); });
		const auto b = emit([&] { divisions(true); });
		compareKernels(sign ? "signed division" : "unsigned division", a.first, b.first, a.second, b.second, start, expected, 131072);
	}
}
}
#endif
