// SPDX-License-Identifier: GPL-3.0-or-later
// Lock-free, signal-safe JIT block registry for EE (BaseblockEx) and VU1 (microVU).
//
// Design invariants:
// - Single writer per table (EE thread for EE, VU1/MTVU thread for VU1).
// - Entries are appended in monotonically non-decreasing host_start order between resets.
// - Readers (sampler thread, crash handler, thread-dump signal handler) never take locks,
//   never allocate, and never dereference guest RAM: guest instructions are snapshotted into
//   a host-owned arena at compile time and validated under an even/odd sequence lock.

#include "ps4_jit_prof.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace
{

constexpr uint32_t kEECapacity = 65536;
constexpr uint32_t kEEArenaBytes = 4u * 1024u * 1024u;
constexpr uint32_t kVU1Capacity = 16384;
constexpr uint32_t kVU1ArenaBytes = 1u * 1024u * 1024u;
constexpr uint32_t kMaxDumpGuestBytes = 64u * 1024u;
constexpr uint32_t kMaxDumpX86Bytes = 256u * 1024u;
constexpr uint32_t kHfncMagic = 0x434E4648u; // 'HFNC'

struct JitBlockEntry
{
	uint64_t host_start;
	uint32_t host_size;
	uint32_t guest_start;
	uint32_t guest_size;
	uint32_t arena_off;
};

struct alignas(64) JitTable
{
	std::atomic<uint64_t> seq{0}; // even = valid, odd = reset in progress
	std::atomic<uint32_t> count{0};
	std::atomic<bool> ready{false};
	uint32_t capacity = 0;
	uint64_t code_lo = 0;
	uint64_t code_hi = 0;
	JitBlockEntry* entries = nullptr;
	uint8_t* guest_arena = nullptr;
	uint32_t arena_cap = 0;
	uint32_t arena_used = 0;
};

JitTable g_tables[2];
std::atomic<bool> g_jit_prof_enabled{false};

JitTable& tableFor(OrbisJitKind kind)
{
	return g_tables[kind == OrbisJitKind::VU1 ? 1 : 0];
}

void ensureAllocated(JitTable& t, OrbisJitKind kind)
{
	if (t.ready.load(std::memory_order_acquire) || t.code_lo >= t.code_hi)
		return;
	const uint32_t cap = (kind == OrbisJitKind::VU1) ? kVU1Capacity : kEECapacity;
	const uint32_t arena_cap = (kind == OrbisJitKind::VU1) ? kVU1ArenaBytes : kEEArenaBytes;
	auto* entries = static_cast<JitBlockEntry*>(std::calloc(cap, sizeof(JitBlockEntry)));
	auto* arena = static_cast<uint8_t*>(std::calloc(1, arena_cap));
	if (!entries || !arena)
	{
		std::free(entries);
		std::free(arena);
		return;
	}
	t.entries = entries;
	t.guest_arena = arena;
	t.capacity = cap;
	t.arena_cap = arena_cap;
	t.arena_used = 0;
	t.count.store(0, std::memory_order_relaxed);
	t.ready.store(true, std::memory_order_release);
}

const JitTable* tableForAddress(uint64_t addr)
{
	for (const JitTable& t : g_tables)
	{
		if (t.ready.load(std::memory_order_acquire) && addr >= t.code_lo && addr < t.code_hi)
			return &t;
	}
	return nullptr;
}

int findEntry(const JitTable& t, uint32_t n, uint64_t rip)
{
	uint32_t lo = 0;
	uint32_t hi = n;
	while (lo < hi)
	{
		const uint32_t mid = lo + ((hi - lo) >> 1);
		if (t.entries[mid].host_start <= rip)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo == 0)
		return -1;
	const uint32_t idx = lo - 1;
	const JitBlockEntry& e = t.entries[idx];
	if (rip >= e.host_start && rip - e.host_start < e.host_size)
		return static_cast<int>(idx);
	return -1;
}

bool writeAll(int fd, const void* data, size_t size)
{
	const auto* p = static_cast<const uint8_t*>(data);
	size_t left = size;
	while (left > 0)
	{
		const ssize_t w = write(fd, p, left);
		if (w <= 0)
			return false;
		p += w;
		left -= static_cast<size_t>(w);
	}
	return true;
}

void publishEntry(JitTable& t, uint64_t host_start, uint32_t host_size, uint32_t guest_start,
                  uint32_t arena_off, uint32_t stored_guest_size)
{
	const uint32_t idx = t.count.load(std::memory_order_relaxed);
	if (idx >= t.capacity)
		return;
	if (idx > 0 && host_start < t.entries[idx - 1].host_start)
		return;

	JitBlockEntry& e = t.entries[idx];
	e.host_start = host_start;
	e.host_size = host_size;
	e.guest_start = guest_start;
	e.guest_size = stored_guest_size;
	e.arena_off = arena_off;
	t.count.store(idx + 1, std::memory_order_release);
}

} // namespace

void OrbisJitProfSetEnabled(bool on)
{
	g_jit_prof_enabled.store(on, std::memory_order_release);
	if (on)
	{
		ensureAllocated(g_tables[0], OrbisJitKind::EE);
		ensureAllocated(g_tables[1], OrbisJitKind::VU1);
	}
}

bool OrbisJitProfIsEnabled()
{
	return g_jit_prof_enabled.load(std::memory_order_acquire);
}

void OrbisJitProfInit(OrbisJitKind kind, uint64_t code_lo, uint64_t code_hi)
{
	JitTable& t = tableFor(kind);
	if (t.ready.load(std::memory_order_acquire))
	{
		t.seq.fetch_add(1, std::memory_order_acq_rel);
		t.count.store(0, std::memory_order_release);
		t.arena_used = 0;
		t.code_lo = code_lo;
		t.code_hi = code_hi;
		t.seq.fetch_add(1, std::memory_order_release);
		return;
	}

	t.code_lo = code_lo;
	t.code_hi = code_hi;
	if (!g_jit_prof_enabled.load(std::memory_order_acquire))
		return;

	ensureAllocated(t, kind);
}

void OrbisJitProfReset(OrbisJitKind kind)
{
	JitTable& t = tableFor(kind);
	if (!t.ready.load(std::memory_order_acquire))
		return;
	t.seq.fetch_add(1, std::memory_order_acq_rel);
	t.count.store(0, std::memory_order_release);
	t.arena_used = 0;
	t.seq.fetch_add(1, std::memory_order_release);
}

void OrbisJitProfAddBlock(OrbisJitKind kind, uint64_t host_start, uint32_t host_size,
                          uint32_t guest_start, const void* guest_bytes, uint32_t guest_size)
{
	JitTable& t = tableFor(kind);
	if (!t.ready.load(std::memory_order_acquire) || host_size == 0 || host_start < t.code_lo || host_start >= t.code_hi)
		return;

	uint32_t arena_off = UINT32_MAX;
	uint32_t stored_guest_size = 0;
	if (guest_bytes && guest_size > 0 && guest_size <= kMaxDumpGuestBytes &&
		t.arena_used <= t.arena_cap && guest_size <= t.arena_cap - t.arena_used)
	{
		arena_off = t.arena_used;
		std::memcpy(t.guest_arena + arena_off, guest_bytes, guest_size);
		t.arena_used += guest_size;
		stored_guest_size = guest_size;
	}

	publishEntry(t, host_start, host_size, guest_start, arena_off, stored_guest_size);
}

void OrbisJitProfAddBlockWrapped(OrbisJitKind kind, uint64_t host_start, uint32_t host_size,
                                 uint32_t guest_start, const void* mem_base, uint32_t mem_mask,
                                 uint32_t offset_bytes, uint32_t guest_size)
{
	JitTable& t = tableFor(kind);
	if (!t.ready.load(std::memory_order_acquire) || host_size == 0 || host_start < t.code_lo || host_start >= t.code_hi)
		return;

	uint32_t arena_off = UINT32_MAX;
	uint32_t stored_guest_size = 0;
	if (mem_base && mem_mask > 0 && guest_size > 0 && guest_size <= kMaxDumpGuestBytes &&
		t.arena_used <= t.arena_cap && guest_size <= t.arena_cap - t.arena_used)
	{
		const auto* src = static_cast<const uint8_t*>(mem_base);
		const uint32_t total = mem_mask + 1u;
		const uint32_t start = offset_bytes & mem_mask;
		const uint32_t copy_len = std::min(guest_size, total);
		const uint32_t first = std::min(copy_len, total - start);
		arena_off = t.arena_used;
		std::memcpy(t.guest_arena + arena_off, src + start, first);
		if (copy_len > first)
			std::memcpy(t.guest_arena + arena_off + first, src, copy_len - first);
		t.arena_used += copy_len;
		stored_guest_size = copy_len;
	}

	publishEntry(t, host_start, host_size, guest_start, arena_off, stored_guest_size);
}

extern "C" int ps4_jit_owner(uint64_t rip, uint32_t* guest_start, uint64_t* host_start)
{
	const JitTable* t = tableForAddress(rip);
	if (!t)
		return 0;

	const uint64_t s0 = t->seq.load(std::memory_order_acquire);
	if (s0 & 1u)
		return 0;

	const uint32_t n = t->count.load(std::memory_order_acquire);
	if (n == 0 || n > t->capacity)
		return 0;

	const int idx = findEntry(*t, n, rip);
	if (idx < 0)
		return 0;

	const uint32_t g = t->entries[idx].guest_start;
	const uint64_t h = t->entries[idx].host_start;
	if (t->seq.load(std::memory_order_acquire) != s0)
		return 0;

	if (guest_start)
		*guest_start = g;
	if (host_start)
		*host_start = h;
	return 1;
}

extern "C" void ps4_jit_dump_function(int fd, uint32_t guest_start, uint64_t host_start, uint32_t samples)
{
	if (fd < 0)
		return;

	const JitTable* t = tableForAddress(host_start);
	if (!t)
		return;

	const uint64_t s0 = t->seq.load(std::memory_order_acquire);
	if (s0 & 1u)
		return;

	const uint32_t n = t->count.load(std::memory_order_acquire);
	if (n == 0 || n > t->capacity)
		return;

	const int idx = findEntry(*t, n, host_start);
	if (idx < 0)
		return;

	const JitBlockEntry entry = t->entries[idx];
	if (entry.host_start != host_start || entry.guest_start != guest_start)
		return;

	const uint32_t x86_size = std::min(entry.host_size, kMaxDumpX86Bytes);
	const uint32_t guest_size = (entry.arena_off != UINT32_MAX && entry.arena_off + entry.guest_size <= t->arena_cap)
	                                ? std::min(entry.guest_size, kMaxDumpGuestBytes)
	                                : 0u;
	if (x86_size == 0)
		return;

	const size_t total = 28u + guest_size + x86_size;
	auto* buf = static_cast<uint8_t*>(std::malloc(total));
	if (!buf)
		return;

	const uint32_t hdr32[5] = {kHfncMagic, guest_start, guest_size, x86_size, samples};
	std::memcpy(buf, hdr32, sizeof(hdr32));
	std::memcpy(buf + 20, &host_start, sizeof(host_start));
	if (guest_size > 0)
		std::memcpy(buf + 28, t->guest_arena + entry.arena_off, guest_size);
	std::memcpy(buf + 28 + guest_size, reinterpret_cast<const void*>(host_start), x86_size);

	const bool consistent = (t->seq.load(std::memory_order_acquire) == s0);
	if (consistent)
		writeAll(fd, buf, total);
	std::free(buf);
}
