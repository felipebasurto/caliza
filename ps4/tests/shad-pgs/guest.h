// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "protocol.h"
namespace ShadPGS
{
extern bool active;
void reset();
void transfer(const uint8_t* mem, uint32_t words);
void read_fifo(uint8_t* mem, uint32_t words);
void vsync(const void* regs, uint32_t field, bool written);
}
