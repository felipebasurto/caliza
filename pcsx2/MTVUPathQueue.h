// SPDX-License-Identifier: GPL-3.0+
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

// Only PATH1 carries MTVU packets. One producer (VU1), one consumer (MTGS).
// Packet order is also byte retirement order, including padding on a GIF buffer wrap.
template <uint32_t Capacity>
class MTVUPathQueue
{
	static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0);
	static constexpr uint32_t Mask = Capacity - 1;

public:
	struct Packet
	{
		uint32_t offset, size, byte_end;
	};

	// Only with both threads quiescent, never on a soft GIF reset.
	void Reset()
	{
		m_write.store(0, std::memory_order_relaxed);
		m_read.store(0, std::memory_order_relaxed);
		m_returned.store(0, std::memory_order_relaxed);
		m_written = 0;
		m_cached_read = 0;
		m_cached_returned = 0;
		m_unpublished_bytes = 0;
		m_last_byte_end = 0;
	}

	bool Push(uint32_t offset, uint32_t size, uint32_t padding)
	{
		const uint32_t write = m_write.load(std::memory_order_relaxed);
		const uint32_t next = (write + 1) & Mask;
		if (next == m_cached_read)
		{
			m_cached_read = m_read.load(std::memory_order_acquire);
			if (next == m_cached_read)
				return false;
		}
		m_written += size + padding;
		m_packets[write] = {offset, size, m_written};
		m_write.store(next, std::memory_order_release);
		return true;
	}

	// Producer only. This is the published retirement watermark, so it can
	// overstate occupancy by less than one publication batch while MTGS is
	// actively draining. It is exact after the consumer's Flush. Unsigned
	// subtraction remains exact across 4 GiB rollovers: outstanding bytes are
	// bounded by the much smaller GIF path buffer.
	uint32_t PendingBytes() const
	{
		return m_written - m_returned.load(std::memory_order_acquire);
	}

	// Called before each buffer write. A stale watermark only overstates
	// occupancy; refresh before blocking rather than bouncing MTGS's line
	// on every XGKICK. Writes and wrap padding are bounded by one lap.
	bool Fits(int32_t limit)
	{
		if (limit < 0)
			return false;
		if (m_written - m_cached_returned <= static_cast<uint32_t>(limit))
			return true;
		m_cached_returned = m_returned.load(std::memory_order_acquire);
		return m_written - m_cached_returned <= static_cast<uint32_t>(limit);
	}

	uint32_t PendingPackets() const
	{
		const uint32_t write = m_write.load(std::memory_order_acquire);
		return (write - m_read.load(std::memory_order_acquire)) & Mask;
	}

	// Consumer only, after acquiring the corresponding XGKICK semaphore credits.
	const Packet& Peek(uint32_t ahead = 0) const
	{
		return m_packets[(m_read.load(std::memory_order_relaxed) + ahead) & Mask];
	}

	void Pop()
	{
		const uint32_t read = m_read.load(std::memory_order_relaxed);
		const uint32_t byte_end = m_packets[read].byte_end;
		// Descriptor retirement is exact, but byte retirement is published in
		// batches. The producer's byte check is conservative, so a stale byte
		// watermark cannot let it overwrite data MTGS is still reading. Keeping
		// the two producer-visible counters on separate cache lines also means
		// the producer does not pull the descriptor-retirement line merely to
		// read the byte watermark.
		m_unpublished_bytes += byte_end - m_last_byte_end;
		m_last_byte_end = byte_end;
		if (m_unpublished_bytes >= ReturnBatchBytes)
			PublishReturned(byte_end);
		m_read.store((read + 1) & Mask, std::memory_order_release);
	}

	// Consumer only, before it can sleep waiting for more XGKICK work and when
	// the MTGS ring becomes empty. Without this a producer blocked on byte room
	// could otherwise wait for a watermark the sleeping consumer never published.
	void Flush()
	{
		if (m_unpublished_bytes)
			PublishReturned(m_last_byte_end);
	}

private:
	static constexpr uint32_t ReturnBatchBytes = 65536;

	void PublishReturned(uint32_t byte_end)
	{
		m_returned.store(byte_end, std::memory_order_release);
		m_unpublished_bytes = 0;
	}

	std::unique_ptr<Packet[]> m_packets{new Packet[Capacity]};
	alignas(64) std::atomic<uint32_t> m_write{0};
	uint32_t m_written = 0;
	uint32_t m_cached_read = 0;
	uint32_t m_cached_returned = 0;
	alignas(64) std::atomic<uint32_t> m_read{0};
	// Consumer-local batch state shares the descriptor-retirement line, which
	// the producer only reads when the descriptor ring is nearly full.
	uint64_t m_unpublished_bytes = 0;
	uint32_t m_last_byte_end = 0;
	alignas(64) std::atomic<uint32_t> m_returned{0};
};
