// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

namespace ShadPGS
{
// Little endian. The local stream carries raw GIF data and privileged registers.
// Only the renderer writes pixels. Empty scanouts carry zero dimensions.
enum class Op : uint32_t { Reset, Transfer, ReadFIFO, VSync };
struct Request
{
	Op op;
	uint32_t value;
};
struct Response
{
	uint32_t width, height, reuse;
};
constexpr uint32_t Registers = 0x2000;
constexpr uint32_t MaxWords = 1u << 20;
constexpr uint32_t MaxSide = 2048;
constexpr uint32_t Field = 1, Written = 2, ReadPixels = 4;
static_assert(sizeof(Request) == 8 && sizeof(Response) == 12);
}
