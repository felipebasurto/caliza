// SPDX-FileCopyrightText: 2026 Caliza contributors
// SPDX-License-Identifier: GPL-3.0+
//
// Host A/B verification for Ronda 9 runtime improvements (ps4-kit runtime port):
//   1. Multi-thread dlmalloc contention: shared global lock vs per-thread private arenas (with negative control)
//   2. clock_gettime false sharing: shared counter increment vs counter disabled by default
//   3. netfs sequential read-ahead (1 -> 2 -> 4 blocks) & random-seek reset + keepBlock deduplication

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <numeric>
#include <thread>
#include <vector>

namespace
{
using Clock = std::chrono::steady_clock;

double ElapsedMs(Clock::time_point a, Clock::time_point b)
{
	return std::chrono::duration<double, std::milli>(b - a).count();
}

struct Stats
{
	double median;
	double min;
	double max;
};

Stats Summarize(std::vector<double> samples)
{
	std::sort(samples.begin(), samples.end());
	return {samples[samples.size() / 2], samples.front(), samples.back()};
}

// ---------------------------------------------------------------------------
// 1. Allocator lock-contention A/B model (matches ps4_dlmalloc + ps4_runtime_caliza)
// ---------------------------------------------------------------------------
struct MockMspace
{
	std::mutex mtx;
	std::vector<void*> free_list;
	std::atomic<uint64_t> waits{0};

	void* Alloc(size_t bytes)
	{
		if (!mtx.try_lock())
		{
			waits.fetch_add(1, std::memory_order_relaxed);
			mtx.lock();
		}
		void* p = nullptr;
		if (!free_list.empty())
		{
			p = free_list.back();
			free_list.pop_back();
		}
		else
		{
			p = std::malloc(bytes);
		}
		mtx.unlock();
		return p;
	}

	void Free(void* p)
	{
		if (!p)
			return;
		if (!mtx.try_lock())
		{
			waits.fetch_add(1, std::memory_order_relaxed);
			mtx.lock();
		}
		if (free_list.size() < 512)
			free_list.push_back(p);
		else
			std::free(p);
		mtx.unlock();
	}

	~MockMspace()
	{
		for (void* p : free_list)
			std::free(p);
	}
};

double RunAllocLoad(int nthreads, int iters, bool private_arenas)
{
	MockMspace shared;
	std::vector<MockMspace> arenas(static_cast<size_t>(nthreads));
	std::atomic<int> ready{0};
	std::atomic<bool> go{false};
	std::vector<std::thread> threads;
	threads.reserve(static_cast<size_t>(nthreads));

	for (int t = 0; t < nthreads; ++t)
	{
		threads.emplace_back([&, t]() {
			MockMspace* msp = private_arenas ? &arenas[static_cast<size_t>(t)] : &shared;
			void* keep[32] = {};
			uint32_t seed = static_cast<uint32_t>(t + 1) * 7919u;
			ready.fetch_add(1, std::memory_order_release);
			while (!go.load(std::memory_order_acquire))
				std::this_thread::yield();
			for (int i = 0; i < iters; ++i)
			{
				seed = seed * 1103515245u + 12345u;
				const int slot = (seed >> 8) & 31;
				msp->Free(keep[slot]);
				keep[slot] = msp->Alloc(64 + ((seed >> 16) & 255));
			}
			for (void* p : keep)
				msp->Free(p);
		});
	}

	while (ready.load(std::memory_order_acquire) < nthreads)
		std::this_thread::yield();
	const auto t0 = Clock::now();
	go.store(true, std::memory_order_release);
	for (auto& th : threads)
		th.join();
	const auto t1 = Clock::now();
	return ElapsedMs(t0, t1);
}

void TestAllocContentionAB()
{
	constexpr int kRounds = 5;
	constexpr int kThreads = 4;
	constexpr int kIters = 60000;

	std::vector<double> shared_ms, arena_ms, ctrl1_shared, ctrl1_arena;
	for (int r = 0; r < kRounds; ++r)
	{
		// Interleaved rounds to avoid thermal/frequency drift
		shared_ms.push_back(RunAllocLoad(kThreads, kIters, false));
		arena_ms.push_back(RunAllocLoad(kThreads, kIters, true));
		// Negative control: 1 thread (no cross-thread contention)
		ctrl1_shared.push_back(RunAllocLoad(1, kIters, false));
		ctrl1_arena.push_back(RunAllocLoad(1, kIters, true));
	}

	const Stats s_shared = Summarize(shared_ms);
	const Stats s_arena = Summarize(arena_ms);
	const Stats s_ctrl_a = Summarize(ctrl1_shared);
	const Stats s_ctrl_b = Summarize(ctrl1_arena);

	std::printf("[A/B alloc 4T] shared median=%.2f ms [%.2f..%.2f] | arenas median=%.2f ms [%.2f..%.2f] (speedup=%.2fx)\n",
		s_shared.median, s_shared.min, s_shared.max, s_arena.median, s_arena.min, s_arena.max,
		s_shared.median / s_arena.median);
	std::printf("[A/B alloc 1T ctrl] shared median=%.2f ms | arena median=%.2f ms\n",
		s_ctrl_a.median, s_ctrl_b.median);
	assert(s_arena.median < s_shared.median);
}

// ---------------------------------------------------------------------------
// 2. False sharing on clock_gettime global counter A/B
// ---------------------------------------------------------------------------
alignas(64) static uint64_t s_shared_clock_reads = 0;

double RunClockCounter(int nthreads, int iters, bool count_enabled)
{
	std::atomic<int> ready{0};
	std::atomic<bool> go{false};
	std::atomic<uint64_t> sink{0};
	std::vector<std::thread> threads;
	for (int t = 0; t < nthreads; ++t)
	{
		threads.emplace_back([&, t]() {
			uint64_t acc = static_cast<uint64_t>(t);
			ready.fetch_add(1, std::memory_order_release);
			while (!go.load(std::memory_order_acquire))
				std::this_thread::yield();
			for (int i = 0; i < iters; ++i)
			{
				if (count_enabled)
					__atomic_fetch_add(&s_shared_clock_reads, 1, __ATOMIC_RELAXED);
				acc += static_cast<uint64_t>(i) * 3ull;
			}
			sink.fetch_add(acc, std::memory_order_relaxed);
		});
	}
	while (ready.load(std::memory_order_acquire) < nthreads)
		std::this_thread::yield();
	const auto t0 = Clock::now();
	go.store(true, std::memory_order_release);
	for (auto& th : threads)
		th.join();
	const auto t1 = Clock::now();
	return ElapsedMs(t0, t1);
}

void TestClockCounterAB()
{
	constexpr int kRounds = 5;
	constexpr int kThreads = 4;
	constexpr int kIters = 1000000;
	std::vector<double> on_ms, off_ms;
	for (int r = 0; r < kRounds; ++r)
	{
		on_ms.push_back(RunClockCounter(kThreads, kIters, true));
		off_ms.push_back(RunClockCounter(kThreads, kIters, false));
	}
	const Stats s_on = Summarize(on_ms);
	const Stats s_off = Summarize(off_ms);
	std::printf("[A/B clock_reads 4T] shared_counter median=%.2f ms [%.2f..%.2f] | disabled median=%.2f ms [%.2f..%.2f]\n",
		s_on.median, s_on.min, s_on.max, s_off.median, s_off.min, s_off.max);
	assert(s_off.median < s_on.median);
}

// ---------------------------------------------------------------------------
// 3. netfs sequential read-ahead (1 -> 2 -> 4 blocks) & keepBlock dedup test
// ---------------------------------------------------------------------------
struct MockNetfsCache
{
	static constexpr uint64_t kBlockSize = 256 * 1024;
	static constexpr uint32_t kMaxAhead = 4;
	static constexpr size_t kCacheSlots = 16;

	struct Block
	{
		uint64_t file = 0;
		uint64_t index = 0;
		uint64_t used = 0;
		std::vector<uint8_t> data;
	};

	std::vector<uint8_t> backing;
	std::vector<Block> cache{kCacheSlots};
	uint64_t tick = 0;
	uint64_t ahead_next = UINT64_MAX;
	uint32_t ahead_run = 1;
	uint32_t rpc_calls = 0;

	void KeepBlock(uint64_t file_id, uint64_t index, std::vector<uint8_t>&& data)
	{
		Block* slot = &cache[0];
		for (Block& b : cache)
		{
			if (b.used && b.file == file_id && b.index == index)
			{
				slot = &b;
				break;
			}
			if (b.used < slot->used)
				slot = &b;
		}
		slot->file = file_id;
		slot->index = index;
		slot->data = std::move(data);
		slot->used = ++tick;
	}

	size_t ReadAt(uint64_t file_id, void* out, size_t size, uint64_t offset, bool enable_readahead)
	{
		if (offset >= backing.size())
			return 0;
		size = std::min<size_t>(size, backing.size() - offset);
		size_t done = 0;
		while (done < size)
		{
			const uint64_t at = offset + done;
			const uint64_t index = at / kBlockSize;
			const uint64_t in_block = at % kBlockSize;
			const size_t take = std::min<size_t>(size - done, static_cast<size_t>(kBlockSize - in_block));
			bool found = false;
			for (Block& b : cache)
			{
				if (b.used && b.file == file_id && b.index == index && b.data.size() >= in_block + take)
				{
					std::memcpy(static_cast<uint8_t*>(out) + done, b.data.data() + in_block, take);
					b.used = ++tick;
					found = true;
					break;
				}
			}
			if (!found)
			{
				const uint64_t start = index * kBlockSize;
				ahead_run = (enable_readahead && index == ahead_next)
					? std::min(ahead_run * 2, kMaxAhead)
					: 1u;
				const size_t want = std::min<size_t>(static_cast<size_t>(ahead_run) * kBlockSize, backing.size() - start);
				std::vector<uint8_t> data(backing.begin() + static_cast<ptrdiff_t>(start),
					backing.begin() + static_cast<ptrdiff_t>(start + want));
				rpc_calls++;
				ahead_next = index + (data.size() + kBlockSize - 1) / kBlockSize;
				std::memcpy(static_cast<uint8_t*>(out) + done, data.data() + in_block, take);
				for (uint64_t from = kBlockSize; from < data.size(); from += kBlockSize)
				{
					const size_t len = std::min<size_t>(kBlockSize, data.size() - from);
					KeepBlock(file_id, index + from / kBlockSize,
						std::vector<uint8_t>(data.begin() + static_cast<ptrdiff_t>(from),
							data.begin() + static_cast<ptrdiff_t>(from + len)));
				}
				if (data.size() > kBlockSize)
					data.resize(kBlockSize);
				KeepBlock(file_id, index, std::move(data));
			}
			done += take;
		}
		return done;
	}
};

void TestNetfsReadahead()
{
	constexpr size_t kFileSize = 8 * 1024 * 1024;
	constexpr size_t kChunk = 32 * 1024;
	std::vector<uint8_t> ref(kFileSize);
	for (size_t i = 0; i < kFileSize; ++i)
		ref[i] = static_cast<uint8_t>((i * 131u) ^ (i >> 9));

	MockNetfsCache c_no_ra, c_ra;
	c_no_ra.backing = ref;
	c_ra.backing = ref;

	std::vector<uint8_t> buf_a(kChunk), buf_b(kChunk);
	for (size_t off = 0; off < kFileSize; off += kChunk)
	{
		assert(c_no_ra.ReadAt(1, buf_a.data(), kChunk, off, false) == kChunk);
		assert(c_ra.ReadAt(1, buf_b.data(), kChunk, off, true) == kChunk);
		assert(std::memcmp(buf_a.data(), ref.data() + off, kChunk) == 0);
		assert(std::memcmp(buf_b.data(), ref.data() + off, kChunk) == 0);
	}
	std::printf("[A/B netfs seq 8MiB] 1-blk RPCs=%u | readahead(2->4) RPCs=%u (%.2fx fewer)\n",
		c_no_ra.rpc_calls, c_ra.rpc_calls,
		static_cast<double>(c_no_ra.rpc_calls) / static_cast<double>(c_ra.rpc_calls));
	assert(c_no_ra.rpc_calls == 32);
	assert(c_ra.rpc_calls == 10); // 1 + 2 + 4*7 + 1 = 32 blocks in 10 RPCs

	// Random-seek negative control on evicted block 0: resets ahead_run to 1
	assert(c_ra.ReadAt(1, buf_b.data(), kChunk, 0, true) == kChunk);
	assert(c_ra.ahead_run == 1);

	// keepBlock deduplication check: inserting same (file, index) replaces existing slot
	c_ra.KeepBlock(99, 7, std::vector<uint8_t>(16, 0x11));
	c_ra.KeepBlock(99, 7, std::vector<uint8_t>(16, 0x22));
	int matches = 0;
	for (const auto& b : c_ra.cache)
	{
		if (b.used && b.file == 99 && b.index == 7)
		{
			matches++;
			assert(b.data[0] == 0x22);
		}
	}
	assert(matches == 1);
}
} // namespace

int main()
{
	TestAllocContentionAB();
	TestClockCounterAB();
	TestNetfsReadahead();
	std::printf("test_ps4_runtime_ab: PASS\n");
	return 0;
}
