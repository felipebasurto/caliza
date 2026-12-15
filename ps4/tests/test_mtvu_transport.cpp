// SPDX-License-Identifier: GPL-3.0-or-later
// Run with --bench to time the transport only. No ROM, BIOS, GPU or guest execution.
#include "common/boost_spsc_queue.hpp"
#include "pcsx2/MTVUPathQueue.h"
#include "pcsx2/MTVUUnpack.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <thread>

#ifdef NDEBUG
#error "This test uses assertions; build without -DNDEBUG"
#endif

namespace
{
constexpr unsigned Capacity = 65536;
using Queue = MTVUPathQueue<Capacity>;

// The fields crossing from vifUnpackSetup into dVifUnpack. Keep the reference
// independent from the packed format, including the special V3-16 alignment.
struct Vif
{
	struct { uint32_t addr, size, cmd; uint16_t wl, cl; } tag;
	int cmd, pass, cl;
	uint8_t usn, start_aligned;
};
struct Regs
{
	struct { uint8_t cl, wl, pad[2]; } cycle;
	uint32_t mode, num, mask, itop, top;
};
struct Hot
{
	uint64_t keys01;
	uintptr_t startPtr;
	uint16_t hash_key, length;
};

Hot Reference(const Vif& vif, const Regs& regs)
{
	const uint32_t type = (vif.cmd & 31) | (vif.usn << 5);
	const uint32_t hash = type << 8 | (regs.num & 255);
	uint32_t key = uint32_t(regs.cycle.wl) << 24 | uint32_t(regs.cycle.cl) << 16 |
		uint32_t(vif.start_aligned) << 8 | regs.mode;
	if ((type & 15) != 9)
		key &= 0xffff01ff;
	const bool fill = regs.cycle.cl < (regs.cycle.wl ? regs.cycle.wl : 256);
	const uint32_t mask = (fill || (vif.cmd & 16)) ? regs.mask : 0;
	return {uint64_t(key) << 32 | mask, 1, static_cast<uint16_t>(hash), 16};
}

void CheckUnpacks()
{
	static_assert(sizeof(MTVUUnpack) + 4 == 32);
	std::mt19937 rng(7654);
	for (int cmd = 0x60; cmd < 0x80; ++cmd)
	{
		if ((cmd & 3) == 3 && (cmd & 15) != 15)
			continue;
		for (int num = 1; num <= 256; ++num)
		for (int align = 1; align <= 4; ++align)
		for (int mode = 0; mode <= 3; ++mode)
		for (int usn = 0; usn <= 1; ++usn)
		{
			Vif vif{};
			vif.tag.addr = rng() & 0x3ff0;
			vif.tag.size = rng() % 1025;
			vif.tag.cmd = vif.cmd = cmd;
			vif.tag.wl = rng();
			vif.tag.cl = rng();
			vif.pass = 1;
			vif.usn = usn;
			vif.start_aligned = align;
			Regs regs{};
			regs.cycle.cl = rng();
			regs.cycle.wl = mode ? rng() : 0;
			regs.mode = mode;
			regs.num = num;
			regs.mask = rng();
			regs.top = rng();
			regs.itop = rng();
			const auto p = MTVUUnpack::Encode(vif, regs);
			Hot hot = Reference(vif, regs);
			assert(p.Matches(hot) && p.PayloadWords() == vif.tag.size + 1);
			assert(MTVUUnpack::HotIndex(p.Hash()) < MTVUUnpack::HotSlots);
			assert((MTVUUnpack::HotIndex(p.Hash()) & 15u) == ((hot.hash_key ^ (hot.hash_key >> 4) ^ (hot.hash_key >> 8)) & 15u));
			hot.length = 0x4000 - vif.tag.addr;
			assert(p.Matches(hot));
			++hot.length;
			assert(!p.Matches(hot)); // wrapped writes must fall back
			hot.length = 16;
			hot.keys01 ^= 1;
			assert(!p.Matches(hot));
			hot.keys01 ^= 1;
			hot.startPtr = 0;
			assert(!p.Matches(hot));
			Vif restored{};
			Regs decoded{};
			p.Restore(restored, decoded);
			assert(!std::memcmp(&restored.tag, &vif.tag, sizeof(vif.tag)));
			assert(restored.cmd == cmd && restored.cl == 0 && restored.pass == 1);
			assert(restored.usn == usn && restored.start_aligned == align);
			assert(!std::memcmp(&regs, &decoded, sizeof(regs)));
		}
	}
}

void CheckUnpackConflicts()
{
	// Alternate masked/unmasked and signed/unsigned V4-16 transfers of the
	// same length. All four collided even after warm-up in the 16-slot cache.
	std::array<Hot, 16> old{};
	std::array<Hot, MTVUUnpack::HotSlots> current{};
	unsigned before = 0, after = 0;
	for (unsigned i = 0; i < 4096; ++i)
	{
		Vif vif{};
		vif.cmd = 0x6d | ((i & 1) << 4);
		vif.usn = (i >> 1) & 1;
		Regs regs{};
		regs.num = 8;
		regs.cycle.wl = regs.cycle.cl = 1;
		const auto packet = MTVUUnpack::Encode(vif, regs);
		const auto entry = Reference(vif, regs);
		const unsigned h = entry.hash_key;
		auto& a = old[(h ^ (h >> 4) ^ (h >> 8)) & 15];
		auto& b = current[MTVUUnpack::HotIndex(packet.Hash())];
		before += packet.Matches(a);
		after += packet.Matches(b);
		a = b = entry;
	}
	assert(before == 0 && after == 4092);
	std::printf("VIF1 synthetic flag alternation: %u -> %u direct hits / 4096\n", before, after);
}

// The pre-change PATH1 descriptor and shared byte counter, including MTGS batching.
struct LegacyQueue
{
	struct Packet { uint32_t offset, size; int32_t cycles, padding; };
	ringbuffer_base<Packet, Capacity> packets;
	std::atomic<int> bytes{0};
	uint32_t credit = 0;

	void Reset() { packets.reset(); bytes = 0; credit = 0; }
	uint32_t PendingBytes() const { return bytes.load(std::memory_order_acquire); }
	bool Fits(int32_t limit) const { return bytes.load(std::memory_order_acquire) <= limit; }
	bool Push(uint32_t offset, uint32_t size, uint32_t padding)
	{
		bytes.fetch_add(size + padding, std::memory_order_acq_rel);
		return packets.push({offset, size, 0, static_cast<int32_t>(padding)});
	}
	const Packet& Peek() { return packets.front(); }
	void Pop()
	{
		credit += Peek().size + Peek().padding;
		if (credit >= 65536)
		{
			bytes.fetch_sub(credit, std::memory_order_acq_rel);
			credit = 0;
		}
		packets.pop();
	}
};

void CheckAccounting()
{
	MTVUPathQueue<8> q;
	uint32_t total = 0;
	for (uint32_t i = 0; i < 7; ++i)
	{
		assert(q.Push(i * 16, i * 16, i == 2 ? 2048 : 0));
		total += i * 16 + (i == 2 ? 2048 : 0);
	}
	assert(!q.Push(0, 4096, 128));
	assert(!q.Fits(-1) && q.Fits(total) && !q.Fits(total - 1));
	assert(q.PendingPackets() == 7 && q.PendingBytes() == total);
	for (uint32_t i = 0; i < 7; ++i)
	{
		assert(q.Peek().offset == i * 16);
		if (i < 6)
			assert(q.Peek(1).size == (i + 1) * 16);
		q.Pop();
		total -= i * 16 + (i == 2 ? 2048 : 0);
		q.Flush();
		assert(q.PendingBytes() == total);
		assert(q.Fits(total));
	}
	// Several 32-bit byte-counter rollovers with a packet straddling each wrap.
	assert(q.Push(0, 16368, 16));
	for (uint32_t i = 0; i < 600000; ++i)
	{
		assert(q.Push(0, 16368, 16));
		assert(q.PendingBytes() == 32768);
		assert(!q.Fits(32767) && q.Fits(32768));
		q.Pop();
		q.Flush();
		assert(q.PendingBytes() == 16384);
	}
	q.Reset();
	assert(!q.PendingPackets() && !q.PendingBytes());
}

void CheckBatchedPublication()
{
	MTVUPathQueue<8> q;
	assert(q.Push(0, 20000, 0));
	assert(q.Push(16, 20000, 0));
	assert(q.Push(32, 30000, 0));
	assert(q.PendingBytes() == 70000);

	q.Pop();
	assert(q.PendingPackets() == 2);
	assert(q.PendingBytes() == 70000); // 20,000 bytes retired but still staged
	q.Pop();
	assert(q.PendingPackets() == 1);
	assert(q.PendingBytes() == 70000); // 40,000 bytes staged, still below the batch
	q.Flush();
	assert(q.PendingBytes() == 30000);

	q.Pop();
	assert(!q.PendingPackets());
	assert(q.PendingBytes() == 30000); // empty descriptors do not imply a flushed byte watermark
	assert(q.Push(48, 70000, 0));
	assert(q.PendingBytes() == 100000);
	q.Pop(); // 30,000 staged + 70,000 here crosses the publication batch
	assert(!q.PendingPackets() && !q.PendingBytes());
}

void CheckPublication()
{
	constexpr uint32_t count = 500000;
	MTVUPathQueue<64> q;
	std::array<uint32_t, 31> data{};
	std::atomic<uint32_t> posted{0};
	std::thread consumer([&] {
		for (uint32_t i = 1; i <= count; ++i)
		{
			// As in MTGS, a retired credit implies a published descriptor. Also as
			// in MTGS, staged byte retirement is published before waiting for work.
			bool idle_flushed = false;
			while (posted.load(std::memory_order_acquire) < i)
			{
				if (!idle_flushed)
				{
					q.Flush();
					idle_flushed = true;
				}
				std::this_thread::yield();
			}
			const auto& p = q.Peek();
			assert(p.offset == i % data.size() && data[p.offset] == i);
			q.Pop();
		}
		q.Flush();
	});
	for (uint32_t i = 1; i <= count; ++i)
	{
		while (!q.Fits((data.size() - 1) * sizeof(uint32_t)))
			std::this_thread::yield();
		data[i % data.size()] = i;
		assert(q.Push(i % data.size(), sizeof(uint32_t), 0));
		posted.store(i, std::memory_order_release);
	}
	consumer.join();
	assert(!q.PendingPackets() && !q.PendingBytes());
}

template <typename Q>
double Concurrent(Q& q)
{
	constexpr uint32_t count = 1u << 19;
	q.Reset();
	alignas(128) std::atomic<uint32_t> credits{0};
	uint64_t check = 0;
	const auto start = std::chrono::steady_clock::now();
	std::thread gs([&] {
		for (uint32_t i = 0; i < count;)
		{
			uint32_t ready = 0;
			bool idle_flushed = false;
			// Same credit acquisition as UserspaceSemaphore::TryWaitAll.
			do
			{
				ready = credits.load(std::memory_order_relaxed);
				if (!ready && !idle_flushed)
				{
					if constexpr (requires { q.Flush(); })
						q.Flush();
					idle_flushed = true;
				}
			} while (!ready || !credits.compare_exchange_weak(ready, 0, std::memory_order_acquire, std::memory_order_relaxed));
			i += ready;
			while (ready--)
			{
				check += q.Peek().offset;
				q.Pop();
			}
		}
	});
	for (uint32_t i = 0; i < count; ++i)
	{
		while (!q.Fits((2u << 20) - 1))
			std::this_thread::yield();
		assert(q.Push(i, 128 + (i * 31u & 63u) * 16u, 0));
		credits.fetch_add(1, std::memory_order_release);
	}
	gs.join();
	const auto elapsed = std::chrono::steady_clock::now() - start;
	assert(check == static_cast<uint64_t>(count) * (count - 1) / 2);
	return std::chrono::duration<double, std::nano>(elapsed).count() / count;
}

template <typename Q>
double Replay(Q& q, uint32_t batch)
{
	if (batch == 0)
		return Concurrent(q);
	constexpr uint32_t count = 1u << 20;
	q.Reset();
	uint64_t check = 0;
	const auto start = std::chrono::steady_clock::now();
	for (uint32_t i = 0; i < count; i += batch)
	{
		for (uint32_t j = i; j < i + batch; ++j)
		{
			const uint32_t size = (j * 31u & 63u) * 16u;
			if (size)
				assert(q.Fits((8u << 20) - 1));
			assert(q.Push(j, size, (j & 8191) ? 0 : 1024));
		}
		for (uint32_t j = 0; j < batch; ++j)
		{
			check += q.Peek().offset;
			q.Pop();
		}
	}
	const auto elapsed = std::chrono::steady_clock::now() - start;
	assert(check == static_cast<uint64_t>(count) * (count - 1) / 2);
	return std::chrono::duration<double, std::nano>(elapsed).count() / count;
}

void Benchmark()
{
	LegacyQueue old;
	Queue current;
	std::printf("queue storage: %zu -> %zu bytes\n", 3 * Capacity * sizeof(LegacyQueue::Packet),
		Capacity * sizeof(Queue::Packet));
	for (unsigned batch : {1, 64, 1024, 0})
	{
		std::array<double, 9> a{}, b{};
		Replay(old, batch);
		Replay(current, batch);
		for (size_t i = 0; i < a.size(); ++i)
		{
			if (i % 2)
				b[i] = Replay(current, batch);
			a[i] = Replay(old, batch);
			if (!(i % 2))
				b[i] = Replay(current, batch);
		}
		std::sort(a.begin(), a.end());
		std::sort(b.begin(), b.end());
		std::printf("PATH1 %s %4u median ns/packet: %.2f -> %.2f (%.2fx)\n",
			batch ? "batch" : "threads", batch ? batch : 2, a[4], b[4], a[4] / b[4]);
	}
}
} // namespace

int main(int argc, char** argv)
{
	CheckAccounting();
	CheckBatchedPublication();
	CheckPublication();
	CheckUnpacks();
	CheckUnpackConflicts();
	if (argc == 2 && !std::strcmp(argv[1], "--bench"))
		Benchmark();
	std::puts("MTVU transport: PASS");
}
