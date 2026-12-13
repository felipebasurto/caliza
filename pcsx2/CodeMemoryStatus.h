// SPDX-License-Identifier: GPL-3.0+
#pragma once

namespace SysMemory
{
// Written only during memory map setup/teardown. Keep the live probe result
// visible to the compiler in REC_VU1, THREAD_VU1 and EE/IOP dispatch checks
// without pulling all of Memory.h into Config.h or requiring link-time optimization.
inline bool IsCodeMemoryExecutable()
{
	extern bool s_code_memory_executable;
	return s_code_memory_executable;
}
} // namespace SysMemory
