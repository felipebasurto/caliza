// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "CDVD/CsoFileReader.h"

#include "common/Assertions.h"
#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/Error.h"
#include "common/StringUtil.h"

#include "fmt/format.h"
#include "lz4.h"

#include <zlib.h>

// Implementation of CSO compressed ISO reading, based on:
// https://github.com/unknownbrackets/maxcso/blob/master/README_CSO.md
struct CsoHeader
{
	u8 magic[4];
	u32 header_size;
	u64 total_bytes;
	u32 frame_size;
	u8 ver;
	u8 align;
	u8 reserved[2];
};

static const u32 CSO_READ_BUFFER_SIZE = 256 * 1024;

CsoFileReader::CsoFileReader() = default;

CsoFileReader::~CsoFileReader()
{
	pxAssert(!m_src);
}

bool CsoFileReader::ValidateHeader(const CsoHeader& hdr, Error* error)
{
	if ((hdr.magic[0] != 'C' && hdr.magic[0] != 'Z') || hdr.magic[1] != 'I' || hdr.magic[2] != 'S' || hdr.magic[3] != 'O')
	{
		// Invalid magic, definitely a bad file.
		Error::SetString(error, "File is not a CSO or ZSO.");
		return false;
	}
	if (hdr.ver > 1)
	{
		Error::SetString(error, "Only CSOv1 files are supported.");
		return false;
	}
	if ((hdr.frame_size & (hdr.frame_size - 1)) != 0)
	{
		Error::SetString(error, "CSO frame size must be a power of two.");
		return false;
	}
	if (hdr.frame_size < 2048 || hdr.frame_size > (1u << 20) || hdr.align > 8)
	{
		Error::SetString(error, "Unsupported CSO frame size or index alignment.");
		return false;
	}
	if (!hdr.total_bytes || hdr.total_bytes > 0x1fffffffULL * hdr.frame_size)
	{
		Error::SetString(error, "Invalid CSO frame count.");
		return false;
	}

	// All checks passed, this is a good CSO header.
	return true;
}

bool CsoFileReader::Open2(std::string filename, Error* error)
{
	Close2();
	m_filename = std::move(filename);
	m_src = FileSystem::OpenCFile(m_filename.c_str(), "rb", error);
	if (m_src)
	{
		// Coalesce sequential small CSO/ZSO frame reads into 128 KiB stdio reads, matching ChdFileReader.
		std::setvbuf(m_src, nullptr, _IOFBF, 128 * 1024);
		m_filePos = -1;
	}

	bool success = false;
	if (m_src && ReadFileHeader(error) && InitializeBuffers(error))
	{
		success = true;
	}

	if (!success)
	{
		Close2();
		return false;
	}
	return true;
}

bool CsoFileReader::Precache2(ProgressCallback* progress, Error* error)
{
	if (!m_src)
		return false;

	const s64 size = FileSystem::FSize64(m_src);
	if (size < 0 || !CheckAvailableMemoryForPrecaching(static_cast<u64>(size), error))
		return false;

	m_file_cache_size = static_cast<size_t>(size);
	m_file_cache = std::make_unique_for_overwrite<u8[]>(m_file_cache_size);
	if (FileSystem::FSeek64(m_src, 0, SEEK_SET) != 0 ||
		FileSystem::ReadFileWithProgress(
			m_src, m_file_cache.get(), m_file_cache_size, progress, error) != m_file_cache_size)
	{
		m_file_cache.reset();
		return false;
	}

	m_readBuffer.reset();
	m_readBufferSize = 0;
	std::fclose(m_src);
	m_src = nullptr;
	m_filePos = -1;
	return true;
}

bool CsoFileReader::ReadFileHeader(Error* error)
{
	CsoHeader hdr;

	if (FileSystem::FSeek64(m_src, m_dataoffset, SEEK_SET) != 0 || std::fread(&hdr, 1, sizeof(hdr), m_src) != sizeof(hdr))
	{
		Error::SetString(error, "Failed to read CSO file header.");
		return false;
	}

	if (!ValidateHeader(hdr, error))
		return false;

	m_frameSize = hdr.frame_size;
	// Determine the translation from bytes to frame.
	m_frameShift = 0;
	for (u32 i = m_frameSize; i > 1; i >>= 1)
	{
		++m_frameShift;
	}

	// This is the index alignment (index values need shifting by this amount.)
	m_indexShift = hdr.align;
	m_totalSize = hdr.total_bytes;

	// Check compression method (ZSO=lz4)
	m_uselz4 = hdr.magic[0] == 'Z';

	return true;
}

bool CsoFileReader::InitializeBuffers(Error* error)
{
	// Round up, since part of a frame requires a full frame.
	u32 numFrames = (u32)((m_totalSize + m_frameSize - 1) / m_frameSize);

	// We might read a bit of alignment too, so be prepared.
	if (m_frameSize + (1 << m_indexShift) < CSO_READ_BUFFER_SIZE)
	{
		m_readBufferSize = CSO_READ_BUFFER_SIZE;
	}
	else
	{
		m_readBufferSize = m_frameSize + (1 << m_indexShift);
	}
	m_readBuffer = std::make_unique<u8[]>(m_readBufferSize);

	const u32 indexSize = numFrames + 1;
	m_index = std::make_unique<u32[]>(indexSize);
	if (fread(m_index.get(), sizeof(u32), indexSize, m_src) != indexSize)
	{
		m_filePos = -1;
		Error::SetString(error, "Unable to read index data from CSO.");
		return false;
	}
	m_filePos = static_cast<s64>(m_dataoffset + sizeof(CsoHeader) + static_cast<u64>(indexSize) * sizeof(u32));

	// initialize zlib if not a ZSO
	if (!m_uselz4)
	{
		if (inflateInit2(&m_z_stream, -15) != Z_OK)
		{
			Error::SetString(error, "Unable to initialize zlib for CSO decompression.");
			return false;
		}
	}

	return true;
}

bool CsoFileReader::SeekIfNeeded(u64 offset)
{
	if (m_filePos == static_cast<s64>(offset))
		return true;
	if (FileSystem::FSeek64(m_src, static_cast<s64>(offset), SEEK_SET) != 0)
	{
		m_filePos = -1;
		return false;
	}
	m_filePos = static_cast<s64>(offset);
	return true;
}

size_t CsoFileReader::ReadTracked(void* dst, size_t bytes)
{
	const size_t n = std::fread(dst, 1, bytes, m_src);
	if (m_filePos >= 0)
		m_filePos = (n == bytes) ? (m_filePos + static_cast<s64>(n)) : -1;
	return n;
}

void CsoFileReader::Close2()
{
	{
		std::lock_guard<std::mutex> lock(m_lastReadErrorMutex);
		m_lastReadError.clear();
	}
	m_filename.clear();

	if (m_src)
	{
		fclose(m_src);
		m_src = nullptr;
	}
	m_filePos = -1;
	if (m_file_cache)
		m_file_cache.reset();
	if (!m_uselz4)
		inflateEnd(&m_z_stream);

	m_readBuffer.reset();
	m_readBufferSize = 0;
	m_index.reset();
}

u32 CsoFileReader::GetBlockCount() const
{
	return m_totalSize > m_dataoffset ? static_cast<u32>((m_totalSize - m_dataoffset) / m_blocksize) : 0;
}

std::string CsoFileReader::GetLastReadError() const
{
	std::lock_guard<std::mutex> lock(m_lastReadErrorMutex);
	return m_lastReadError;
}

ThreadedFileReader::Chunk CsoFileReader::ChunkForOffset(u64 offset)
{
	Chunk chunk = {0};
	if (offset >= m_totalSize)
	{
		chunk.chunkID = -1;
	}
	else
	{
		chunk.chunkID = offset >> m_frameShift;
		chunk.length = m_frameSize;
		chunk.offset = chunk.chunkID << m_frameShift;
	}
	return chunk;
}

int CsoFileReader::ReadChunk(void* dst, s64 chunkID)
{
	if (chunkID < 0 || !m_totalSize || static_cast<u64>(chunkID) > ((m_totalSize - 1) >> m_frameShift))
		return -1;

	const u32 frame = chunkID;
	// A final frame can be stored short or padded. Only the logical bytes
	// count, and no partial decode may expose the previous frame's tail.
	const u32 expected = static_cast<u32>(std::min<u64>(m_frameSize, m_totalSize - (static_cast<u64>(frame) << m_frameShift)));

	// Grab the index data for the frame we're about to read.
	const bool compressed = (m_index[frame + 0] & 0x80000000) == 0;
	const u32 index0 = m_index[frame + 0] & 0x7FFFFFFF;
	const u32 index1 = m_index[frame + 1] & 0x7FFFFFFF;

	// Calculate where the compressed payload is (if compressed.)
	if (index1 <= index0)
	{
		std::lock_guard<std::mutex> lock(m_lastReadErrorMutex);
		m_lastReadError = "Invalid CSO/ZSO frame index.";
		return 0;
	}
	const u64 frameRawPos = (u64)index0 << m_indexShift;
	const u64 frameRawSize = (u64)(index1 - index0) << m_indexShift;

	if (!compressed)
	{
		if (frameRawSize < expected)
			return 0;
		if (m_file_cache)
		{
			if (frameRawPos >= m_file_cache_size || m_file_cache_size - frameRawPos < expected)
				return 0;

			std::memcpy(dst, &m_file_cache[frameRawPos], expected);
			return expected;
		}

		// Just read directly, easy.
		if (!SeekIfNeeded(frameRawPos))
		{
			Console.Error("Unable to seek to uncompressed CSO data.");
			return 0;
		}
		return ReadTracked(dst, expected) == expected ? expected : 0;
	}
	else
	{
		// This might be less bytes than frameRawSize in case of padding on the last frame.
		// This is because the index positions must be aligned.
		u32 readRawBytes;
		u8* readBuffer;
		if (m_file_cache)
		{
			if (frameRawPos >= m_file_cache_size)
				return 0;

			readRawBytes = static_cast<u32>(std::min<size_t>(m_file_cache_size - frameRawPos, frameRawSize));
			readBuffer = &m_file_cache[frameRawPos];
		}
		else
		{
			if (frameRawSize > m_readBufferSize)
			{
				Console.Error("Compressed CSO frame exceeds read buffer.");
				return 0;
			}
			if (!SeekIfNeeded(frameRawPos))
			{
				Console.Error("Unable to seek to compressed CSO data.");
				return 0;
			}
			readBuffer = m_readBuffer.get();
			readRawBytes = static_cast<u32>(ReadTracked(m_readBuffer.get(), static_cast<size_t>(frameRawSize)));
		}

		bool success = false;

		if (m_uselz4)
		{
			const int src_size = static_cast<int>(readRawBytes);
			const int dst_size = static_cast<int>(m_frameSize);
			const char* src_buf = reinterpret_cast<const char*>(readBuffer);
			char* dst_buf = static_cast<char*>(dst);
			
			const int res = LZ4_decompress_safe_partial(src_buf, dst_buf, src_size, static_cast<int>(expected), dst_size);
			success = (res == static_cast<int>(expected));
		}
		else
		{
			m_z_stream.next_in = readBuffer;
			m_z_stream.avail_in = readRawBytes;
			m_z_stream.next_out = static_cast<Bytef*>(dst);
			m_z_stream.avail_out = m_frameSize;

			const int status = inflate(&m_z_stream, Z_FINISH);
			success = (status == Z_STREAM_END && m_z_stream.total_out >= expected);
		}

		if (!success)
		{
			const std::string msg = fmt::format("Unable to decompress CSO frame using {}", m_uselz4 ? "lz4" : "zlib");
			Console.Error(msg);
			std::lock_guard<std::mutex> lock(m_lastReadErrorMutex);
			m_lastReadError = msg;
		}
		
		if (!m_uselz4)
			inflateReset(&m_z_stream);

		return success ? expected : 0;
	}
}
