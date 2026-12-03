// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <array>
#include "common/AlignedMalloc.h"

// nVifBlock - Ordered for Hashing; the 'num' and 'upkType' fields are
//             used as the hash bucket selector.
union nVifBlock
{
	// Warning: order depends on the newVifDynaRec code
	struct
	{
		u8 num;        // [00] Num Field
		u8 upkType;    // [01] Unpack Type [usn1:mask1:upk*4]
		u16 length;    // [02] Extra: pre computed Length
		u32 mask;      // [04] Mask Field
		u8 mode;       // [08] Mode Field
		u8 aligned;    // [09] Packet Alignment
		u8 cl;         // [10] CL Field
		u8 wl;         // [11] WL Field
		uptr startPtr; // [12] Start Ptr of RecGen Code
	};

	struct
	{
		u16 hash_key;
		u16 _pad0;
		u32 key0;
		u32 key1;
		uptr value;
	};

	__fi u64 loadKeys01() const
	{
		u64 v;
		std::memcpy(&v, &key0, sizeof(v));
		return v;
	}

}; // 24 bytes on 64-bit
static_assert(offsetof(nVifBlock, key0) == 4 && offsetof(nVifBlock, key1) == 8);

// upkType is 6 bits ((cmd & 0x1f) | (usn << 5)) and num is 8 bits -> hash_key is strictly in [0, 0x3FFF].
#define hSize 0x4000 // [usn*1:mask*1:upk*4:num*8] hash...

// HashBucket is a container which uses a built-in hash function
// to perform quick searches. It is designed around the nVifBlock structure
//
// The hash function is determined by taking the first bytes of data and
// performing a modulus the size of hSize. So the most diverse-data should
// be in the first bytes of the struct. (hence why nVifBlock is specifically sorted)
class HashBucket
{
protected:
	alignas(64) static inline nVifBlock s_empty_cell{};
	std::array<nVifBlock*, hSize> m_bucket;

public:
	HashBucket()
	{
		m_bucket.fill(&s_empty_cell);
	}

	~HashBucket() { clear(); }

	__fi nVifBlock* find(const nVifBlock& dataPtr)
	{
		pxAssert(dataPtr.hash_key < hSize);
		nVifBlock* chainpos = m_bucket[dataPtr.hash_key];
		const u64 want = dataPtr.loadKeys01();

		while (true)
		{
			if (chainpos->loadKeys01() == want && chainpos->startPtr != 0)
				return chainpos;

			if (chainpos->startPtr == 0)
				return nullptr;

			chainpos++;
		}
	}

	void add(const nVifBlock& dataPtr)
	{
		const u32 b = dataPtr.hash_key;
		pxAssert(b < hSize);

		u32 size = bucket_size(dataPtr);

		// Warning there is an extra +1 due to the empty cell
		// Performance note: 64B align to reduce cache miss penalty in `find`
		nVifBlock* cur = m_bucket[b];
		nVifBlock* next = (cur == &s_empty_cell)
			? static_cast<nVifBlock*>(_aligned_malloc(sizeof(nVifBlock) * 2, 64))
			: static_cast<nVifBlock*>(pcsx2_aligned_realloc(cur, sizeof(nVifBlock) * (size + 2), 64, sizeof(nVifBlock) * (size + 1)));
		if (next == nullptr)
		{
			pxFailRel("Failed to allocate HashBucket Chain");
		}
		m_bucket[b] = next;

		// Replace the empty cell by the new block and create a new empty cell
		memcpy(&m_bucket[b][size++], &dataPtr, sizeof(nVifBlock));
		memset(&m_bucket[b][size], 0, sizeof(nVifBlock));

		if (size > 3)
			DevCon.Warning("recVifUnpk: Bucket 0x%04x has %d micro-programs", b, size);
	}

	u32 bucket_size(const nVifBlock& dataPtr)
	{
		nVifBlock* chainpos = m_bucket[dataPtr.hash_key];

		u32 size = 0;

		while (chainpos->startPtr != 0)
		{
			size++;
			chainpos++;
		}

		return size;
	}

	void clear()
	{
		for (auto& bucket : m_bucket)
		{
			if (bucket && bucket != &s_empty_cell)
				_aligned_free(bucket);
			bucket = &s_empty_cell;
		}
	}

	void reset()
	{
		clear();
	}
};
