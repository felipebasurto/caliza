// SPDX-License-Identifier: GPL-3.0+
#pragma once

#include <cstdint>

// Whole VIF1 UNPACKs immediately after vifUnpackSetup have PASS=1, CL=0,
// tag.cmd=cmd and no pending fragment. Hand the consumer its dynarec keys
// instead of serializing both input structures. Split transfers keep the old ABI.
struct MTVUUnpack
{
	uint32_t addr_hash;
	uint32_t mask;
	uint32_t control;
	uint32_t words;
	uint32_t top;
	uint32_t itop;
	uint32_t tag_cycle;

	// Keep the original low four bits so previously independent slots never
	// collide. The two extra bits include the mask and USN command flags.
	static constexpr uint32_t HotSlots = 64;
	static constexpr uint32_t HotIndex(uint32_t hash)
	{
		return (hash ^ (hash >> 4) ^ (hash >> 8)) & (HotSlots - 1);
	}

	static constexpr uint32_t ControlKey(uint32_t hash, uint32_t raw)
	{
		// V3-16 alone distinguishes all source alignments.
		return ((hash >> 8) & 15) == 9 ? raw : raw & 0xffff01ffu;
	}

	template <typename Vif, typename Regs>
	static MTVUUnpack Encode(const Vif& vif, const Regs& regs)
	{
		const uint32_t hash = ((vif.cmd & 31u) << 8) | (uint32_t(vif.usn) << 13) | (regs.num & 255u);
		const uint32_t control = (uint32_t(regs.cycle.wl) << 24) | (uint32_t(regs.cycle.cl) << 16) |
			(uint32_t(vif.start_aligned) << 8) | regs.mode;
		return {(vif.tag.addr << 16) | hash, regs.mask, control, vif.tag.size, regs.top, regs.itop,
			uint32_t(vif.tag.wl) | (uint32_t(vif.tag.cl) << 16)};
	}

	uint32_t Address() const { return addr_hash >> 16; }
	uint32_t Hash() const { return addr_hash & 0x3fffu; }
	uint32_t Command() const { return 0x60u | ((Hash() >> 8) & 31u); }
	uint32_t Count() const { return (Hash() & 255u) ? (Hash() & 255u) : 256u; }
	uint32_t PayloadWords() const { return words + 1; } // preserve the VIF lookahead word

	uint64_t CacheKey() const
	{
		const uint32_t wl = control >> 24;
		const uint32_t cl = (control >> 16) & 255u;
		const bool use_mask = (Hash() & 0x1000u) || cl < (wl ? wl : 256u);
		return (uint64_t(ControlKey(Hash(), control)) << 32) | (use_mask ? mask : 0);
	}

	template <typename Entry>
	bool Matches(const Entry& hot) const
	{
		return hot.hash_key == Hash() && hot.keys01 == CacheKey() && hot.startPtr != 0 &&
			Address() + hot.length <= 0x4000u;
	}

	template <typename Vif, typename Regs>
	void Restore(Vif& vif, Regs& regs) const
	{
		vif.tag.addr = Address();
		vif.tag.size = words;
		vif.tag.cmd = vif.cmd = Command();
		vif.tag.wl = static_cast<uint16_t>(tag_cycle);
		vif.tag.cl = static_cast<uint16_t>(tag_cycle >> 16);
		vif.usn = Hash() >> 13;
		vif.start_aligned = static_cast<uint8_t>(control >> 8);
		vif.pass = 1;
		vif.cl = 0;
		regs.cycle.wl = control >> 24;
		regs.cycle.cl = static_cast<uint8_t>(control >> 16);
		regs.mode = control & 255u;
		regs.num = Count();
		regs.mask = mask;
		regs.top = top;
		regs.itop = itop;
	}
};
static_assert(sizeof(MTVUUnpack) == 7 * sizeof(uint32_t));
