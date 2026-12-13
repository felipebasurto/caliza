// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "CDVD/BlockdumpFileReader.h"
#include "CDVD/ChdFileReader.h"
#include "CDVD/CsoFileReader.h"
#include "CDVD/FlatFileReader.h"
#include "CDVD/GzippedFileReader.h"
#include "CDVD/IsoFileFormats.h"
#include "Config.h"
#include "Host.h"

#include "common/Assertions.h"
#include "common/Console.h"
#include "common/Error.h"
#include "common/Path.h"
#include "common/StringUtil.h"

#include "fmt/format.h"

#include <chrono>
#include <cstdio>

static const char* nameFromType(int type)
{
	switch (type)
	{
		case ISOTYPE_CD:
			return "CD";
		case ISOTYPE_DVD:
			return "DVD";
		case ISOTYPE_AUDIO:
			return "Audio CD";
		case ISOTYPE_DVDDL:
			return "DVD9 (dual-layer)";
		case ISOTYPE_ILLEGAL:
			return "Illegal media";
		default:
			return "Unknown or corrupt";
	}
}

static std::unique_ptr<ThreadedFileReader> GetFileReader(const std::string& path)
{
	const std::string_view extension = Path::GetExtension(path);

	if (StringUtil::compareNoCase(extension, "chd"))
		return std::make_unique<ChdFileReader>();

	if (StringUtil::compareNoCase(extension, "cso") || StringUtil::compareNoCase(extension, "zso"))
		return std::make_unique<CsoFileReader>();

	if (StringUtil::compareNoCase(extension, "gz"))
		return std::make_unique<GzippedFileReader>();

	if (StringUtil::compareNoCase(extension, "dump"))
		return std::make_unique<BlockdumpFileReader>();

	return std::make_unique<FlatFileReader>();
}

int InputIsoFile::ReadSector(u8* dst, uint lsn, uint mode)
{
	if (lsn >= m_blocks)
		return -1;

	// A direct filesystem probe can interrupt a pending drive command. Preserve
	// the completed track in m_readbuffer until the guest asks for its DMA data.
	FinishPendingRead();
	u8 block[CD_FRAMESIZE_RAW];
	if (m_reader->ReadSync(block, lsn, 1) != static_cast<int>(m_layout.block))
		return -1;
	return FormatSector(dst, block, lsn, mode);
}

u8 InputIsoFile::GetTrackType() const noexcept
{
	if (m_type == ISOTYPE_AUDIO)
		return CDVD_AUDIO_TRACK;
	return (m_layout.payload == 24 || m_layout.payload == 8) ? CDVD_MODE2_TRACK : CDVD_MODE1_TRACK;
}

void InputIsoFile::FormatSubQ(u32 lsn, cdvdSubQ* subq) const noexcept
{
	cdvdMakeSingleTrackSubQ(lsn, m_type == ISOTYPE_AUDIO, subq);
}

void InputIsoFile::BeginRead2(uint lsn)
{
	m_current_lsn = lsn;

	if (lsn >= m_blocks)
	{
		// While this usually indicates that the ISO is corrupted, some games do attempt
		// to read past the end of the disc, so don't error here.
		ERROR_LOG("isoFile error: Block index is past the end of file! ({} >= {}).", lsn, m_blocks);
		return;
	}

	// same sector?
	if (lsn == m_read_lsn)
		return;

	if (m_read_inprogress)
		m_reader->CancelRead();
	m_read_lsn = lsn;

	m_reader->BeginRead(m_readbuffer, m_read_lsn, 1);
	m_read_inprogress = true;
}

int InputIsoFile::FinishRead3(u8* dst, uint mode)
{
	// Do nothing for out of bounds disc sector reads. It prevents some games
	// from hanging (All-Star Baseball 2005, Hello Kitty: Roller Rescue,
	// Hot Wheels: Beat That! (NTSC), Ratchet & Clank 3 (PAL),
	// Test Drive: Eve of Destruction, etc.).
	if (m_current_lsn >= m_blocks)
		return 0;

	if (!FinishPendingRead())
		return -1;
	return FormatSector(dst, m_readbuffer, m_current_lsn, mode);
}

bool InputIsoFile::FinishPendingRead()
{
	if (m_read_inprogress)
	{
		m_read_inprogress = false;
		if (m_reader->FinishRead() != static_cast<int>(m_layout.block))
			m_read_lsn = -1; // force retry, never reuse a partial sector
	}
	return m_read_lsn == m_current_lsn;
}

int InputIsoFile::FormatSector(u8* dst, const u8* src, uint lsn, uint mode) const
{
	// Logical reads use the actual data position (Mode 1: 16, Mode 2: 24).
	// Raw modes instead request fixed slices of the original main channel.
	if (mode == CDVD_MODE_2048)
	{
		std::memcpy(dst, src + m_layout.payload, 2048);
		return 0;
	}
	if (mode != CDVD_MODE_2352 && mode != CDVD_MODE_2340 && mode != CDVD_MODE_2328 &&
		mode != CDVD_MODE_2368 && mode != CDVD_MODE_2448)
		return -1;

	const uint skip = mode == CDVD_MODE_2340 ? 12 : mode == CDVD_MODE_2328 ? 24 : 0;
	const uint start = (m_layout.block == 2336 || m_layout.cooked_mode1) ? 16 : m_layout.block == 2048 ? 24 : 0;
	const uint begin = std::max(skip, start);
	const uint end = std::min(2352u, start + m_layout.block);
	if (start > skip)
	{
		std::memset(dst, 0, start - skip);
		if (m_type == ISOTYPE_CD && skip <= 12)
		{
			if (skip == 0)
				std::memset(dst + 1, 0xff, 10);
			lsn_to_msf(dst + (12 - skip), lsn);
			dst[15 - skip] = m_layout.cooked_mode1 ? 1 : 2;
		}
	}
	std::memcpy(dst + (begin - skip), src + (begin - start), end - begin);
	if (end < 2352)
		std::memset(dst + (end - skip), 0, 2352 - end);

	if (mode == CDVD_MODE_2448 && m_layout.block == 2448)
		std::memcpy(dst + 2352, src + 2352, 96);
	else if (mode == CDVD_MODE_2448 || mode == CDVD_MODE_2368)
	{
		cdvdSubQ subq = {};
		FormatSubQ(lsn, &subq);
		if (mode == CDVD_MODE_2368)
			cdvdWriteSubQ16(dst + 2352, subq);
		else
			cdvdWriteSubQ96(dst + 2352, subq);
	}

	return 0;
}

InputIsoFile::InputIsoFile()
{
	_init();
}

InputIsoFile::~InputIsoFile()
{
	Close();
}

void InputIsoFile::_init()
{
	m_type = ISOTYPE_ILLEGAL;
	m_layout = {};
	m_blocks = 0;

	m_read_inprogress = false;
	m_current_lsn = -1;
	m_read_lsn = -1;
	m_reader.reset();
}

bool InputIsoFile::Open(std::string srcfile, Error* error)
{
	Close();
	m_filename = std::move(srcfile);
	m_reader = GetFileReader(m_filename);
	if (!m_reader->Open(m_filename, error))
	{
		m_reader.reset();
		return false;
	}

	if (!Detect())
	{
		const std::string read_err = m_reader ? m_reader->GetLastReadError() : std::string();
		if (!read_err.empty())
			Error::SetStringFmt(error, "Unable to read disc image '{}': {}", Path::GetFileName(m_filename), read_err);
		else
			Error::SetStringFmt(error, "Unable to identify the ISO image type for '{}'", Path::GetFileName(m_filename));
		Close();
		return false;
	}

	m_blocks = m_reader->GetBlockCount();

	Console.WriteLn(Color_StrongBlue, "isoFile open ok: %s", m_filename.c_str());

	Console.WriteLn("  Image type  = %s", nameFromType(m_type));
	//Console.WriteLn("  Fileparts   = %u", m_numparts); // Pointless print, it's 1 unless it says otherwise above
	// PS5 port (vk-285-109): in the release log too, for CHD images (their layout decides these).
	Console.WriteLn("  blocks = %u, offset = %u, blocksize = %u, payload = %u, PVD = %u",
		m_blocks, m_layout.prefix, m_layout.block, m_layout.payload, m_layout.primary);

	return true;
}

bool InputIsoFile::Precache(ProgressCallback* progress, Error* error)
{
	return m_reader->Precache(progress, error);
}

void InputIsoFile::Close()
{
	if (m_reader)
	{
		m_reader->Close();
		m_reader.reset();
	}

	_init();
}

bool InputIsoFile::IsOpened() const
{
	return m_reader != nullptr;
}

bool InputIsoFile::Detect()
{
	if (m_reader->GetBlockCount() < 17)
		return false;

	u8 block[CD_FRAMESIZE_RAW];
	const auto read = [&](const DiscLayout::Layout& layout) -> const u8* {
		m_reader->SetDataOffset(layout.prefix);
		m_reader->SetBlockSize(layout.block);
		if (layout.primary >= m_reader->GetBlockCount() ||
			m_reader->ReadSync(block, layout.primary, 1) != static_cast<int>(layout.block))
			return nullptr;
		return block + layout.payload;
	};
	if (DiscLayout::Detect(m_layout, m_reader->GetNativeBlockSize(), read, m_reader->GetTrackMetadata()))
	{
		const u8* pvd = block + m_layout.payload;
		m_type = (m_reader->GetBlockCount() <= 452849 && (m_layout.block != 2048 || m_layout.cooked_mode1 ||
			(pvd[166] == 0 && pvd[167] == 8))) ? ISOTYPE_CD : ISOTYPE_DVD;
		return true;
	}

	// A failed decompression is not evidence of an audio disc.
	if (!m_reader->GetLastReadError().empty() || m_reader->GetNativeBlockSize() == 2048)
		return false;
	m_layout = {2352, 24};
	m_type = ISOTYPE_AUDIO;
	m_reader->SetDataOffset(0);
	m_reader->SetBlockSize(m_layout.block);
	return true;
}
