// SPDX-License-Identifier: GPL-3.0-or-later
// Lock-free, signal-safe JIT block ownership and code dump support for Caliza PS4 profiling.

#pragma once

#include <cstdint>

enum class OrbisJitKind : uint8_t
{
	EE = 0,
	VU1 = 1,
};

void OrbisJitProfSetEnabled(bool on);
bool OrbisJitProfIsEnabled();
void OrbisJitProfInit(OrbisJitKind kind, uint64_t code_lo, uint64_t code_hi);
void OrbisJitProfReset(OrbisJitKind kind);
void OrbisJitProfAddBlock(OrbisJitKind kind, uint64_t host_start, uint32_t host_size,
                          uint32_t guest_start, const void* guest_bytes, uint32_t guest_size);
void OrbisJitProfAddBlockWrapped(OrbisJitKind kind, uint64_t host_start, uint32_t host_size,
                                 uint32_t guest_start, const void* mem_base, uint32_t mem_mask,
                                 uint32_t offset_bytes, uint32_t guest_size);

extern "C" int ps4_jit_owner(uint64_t rip, uint32_t* guest_start, uint64_t* host_start);
extern "C" void ps4_jit_dump_function(int fd, uint32_t guest_start, uint64_t host_start, uint32_t samples);
