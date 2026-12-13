// PS5 port frontend: the game list (see fe_games.h).
//
// Copyright (C) 2026 swordpdf
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fe_games.h"
#include "../../pcsx2/CDVD/DiscIdentity.h"
#include "../../pcsx2/CDVD/DiscLayout.h"
#include "../../pcsx2/GameDatabaseAliases.h"

#include "libchdr/chd.h" // vk-285-108: CHD images (3rdparty/libchdr)
#include "lz4.h"          // vk-285-113: ZSO images (ps5/third_party/lz4)
#include "zlib.h"         // vk-285-113: CSO images (ps5/third_party/zlib, inflate only)

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace fe
{
namespace
{
// `name` ends in `ext` (".iso", lower case), in any case, and isn't hidden.
bool HasExtension(const char* name, const char* ext)
{
	const size_t n = std::strlen(name), e = std::strlen(ext);
	if (n <= e || name[0] == '.')
		return false;
	for (size_t i = 0; i < e; i++)
		if (std::tolower(static_cast<unsigned char>(name[n - e + i])) != ext[i])
			return false;
	return true;
}

std::string Lower(std::string s)
{
	for (char& c : s)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

std::string Trim(const std::string& s)
{
	size_t a = 0, b = s.size();
	while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
		a++;
	while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
		b--;
	return s.substr(a, b - a);
}

bool ReadAt(int fd, uint64_t offset, void* buf, size_t len)
{
	uint8_t* p = static_cast<uint8_t*>(buf);
	while (len)
	{
		const ssize_t n = pread(fd, p, len, static_cast<off_t>(offset));
		if (n <= 0)
			return false;
		p += n;
		offset += static_cast<uint64_t>(n);
		len -= static_cast<size_t>(n);
	}
	return true;
}

uint32_t Le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

const char* const kRegions[] = {"USA", "Europe", "Japan", "Korea", "Asia", "World", "Australia", "France", "Germany",
	"Italy", "Spain", "UK", "Canada", "Brazil", "Russia", "China", "Taiwan", "Netherlands", "Sweden"};
} // namespace

namespace
{
// A disc image's 2048-byte data sectors, read by number.
class SectorReader
{
public:
	virtual ~SectorReader() = default;

	bool Detect(uint32_t unit = 0, std::string_view track = {})
	{
		m_unit = unit;
		uint8_t header[6];
		return DiscLayout::Detect(m_layout, unit, [&](const DiscLayout::Layout& layout) -> const uint8_t* {
			return ReadBytes(layout.Address(layout.primary, unit), header, sizeof(header)) ? header : nullptr;
		}, track);
	}

	bool ReadPrimary(uint8_t* pvd)
	{
		return Read(m_layout.primary, pvd, 2048) && pvd[0] == 1 && DiscLayout::IsDescriptor(pvd);
	}

	bool Read(uint32_t lba, void* buf, size_t len)
	{
		if ((m_unit ? m_unit : m_layout.block) == 2048)
			return ReadBytes(m_layout.Address(lba, m_unit), buf, len);
		uint8_t* p = static_cast<uint8_t*>(buf);
		for (; len; lba++)
		{
			const size_t n = std::min<size_t>(len, 2048);
			if (!ReadBytes(m_layout.Address(lba, m_unit), p, n))
				return false;
			p += n;
			len -= n;
		}
		return true;
	}

protected:
	virtual bool ReadBytes(uint64_t pos, void* buf, size_t len) = 0;
	DiscLayout::Layout m_layout;
	uint32_t m_unit = 0;
};

class IsoSectors final : public SectorReader
{
public:
	explicit IsoSectors(int fd) : m_fd(fd) {}

private:
	bool ReadBytes(uint64_t pos, void* buf, size_t len) override
	{
		return ReadAt(m_fd, pos, buf, len);
	}

	int m_fd;
};

// vk-285-108: a CHD through libchdr. A DVD image (chdman createdvd) holds 2048-byte units; a CD image
// (createcd) 2448-byte frames (2352 of sector, 96 of subcode). In a frame the data starts 24 bytes in for a
// raw mode 2 track (the PS2's CDs from a .cue/.bin), 16 for raw mode 1, and at 0 for a track chdman got as
// 2048-byte sectors (vk-285-109: createcd from an .iso, which people do with DVD games too), 8 for 2336-byte
// mode 2. Read() stays inside one sector, so a CD sector never spans two frames.
class ChdSectors final : public SectorReader
{
public:
	~ChdSectors() override
	{
		if (m_chd)
			chd_close(m_chd);
	}

	static bool IsHeaderParentChd(const chd_header& child, const chd_header& parent)
	{
		static const uint8_t kZeroMd5[CHD_MD5_BYTES] = {};
		static const uint8_t kZeroSha1[CHD_SHA1_BYTES] = {};
		if (std::memcmp(kZeroMd5, child.parentmd5, CHD_MD5_BYTES) != 0 &&
			std::memcmp(kZeroMd5, parent.md5, CHD_MD5_BYTES) != 0 &&
			std::memcmp(parent.md5, child.parentmd5, CHD_MD5_BYTES) != 0)
			return false;
		if (std::memcmp(kZeroSha1, child.parentsha1, CHD_SHA1_BYTES) != 0 &&
			std::memcmp(kZeroSha1, parent.sha1, CHD_SHA1_BYTES) != 0 &&
			std::memcmp(parent.sha1, child.parentsha1, CHD_SHA1_BYTES) != 0)
			return false;
		return true;
	}

	static chd_error OpenWithParents(const std::string& path, int depth, chd_file** out)
	{
		*out = nullptr;
		chd_error err = chd_open(path.c_str(), CHD_OPEN_READ, nullptr, out);
		if (err != CHDERR_REQUIRES_PARENT)
			return err;
		if (depth >= 8)
			return CHDERR_REQUIRES_PARENT;
		chd_header child_hdr = {};
		if (chd_read_header(path.c_str(), &child_hdr) != CHDERR_NONE)
			return CHDERR_REQUIRES_PARENT;
		const size_t slash = path.rfind('/');
		const std::string dir = slash == std::string::npos ? std::string(".") : path.substr(0, slash);
		DIR* d = opendir(dir.c_str());
		if (!d)
			return CHDERR_REQUIRES_PARENT;
		chd_file* parent = nullptr;
		while (const dirent* e = readdir(d))
		{
			if (e->d_name[0] == '.' || !HasExtension(e->d_name, ".chd"))
				continue;
			const std::string cand = dir + "/" + e->d_name;
			if (cand == path)
				continue;
			chd_header parent_hdr = {};
			if (chd_read_header(cand.c_str(), &parent_hdr) != CHDERR_NONE)
				continue;
			if (!IsHeaderParentChd(child_hdr, parent_hdr))
				continue;
			if (OpenWithParents(cand, depth + 1, &parent) == CHDERR_NONE && parent)
				break;
			parent = nullptr;
		}
		closedir(d);
		if (!parent)
			return CHDERR_REQUIRES_PARENT;
		err = chd_open(path.c_str(), CHD_OPEN_READ, parent, out);
		if (err != CHDERR_NONE)
		{
			// libchdr closes the parent as part of failed child cleanup.
			// Only a failed fopen returned before handing it to the core.
			if (err == CHDERR_FILE_NOT_FOUND)
				chd_close(parent);
			*out = nullptr;
		}
		return err;
	}

	bool Open(const std::string& path)
	{
		const chd_error err = OpenWithParents(path, 0, &m_chd);
		if (err != CHDERR_NONE)
		{
			m_chd = nullptr;
			m_what = std::string("libchdr can't open it: ") + chd_error_string(err);
			return false;
		}
		const chd_header* const h = chd_get_header(m_chd);
		if (!h || !h->hunkbytes || h->unitbytes < 2048 || h->unitbytes > 2448 || h->hunkbytes % h->unitbytes)
		{
			m_what = "libchdr can't open it: unsupported sector or hunk size";
			return false;
		}
		m_hunk_bytes = h->hunkbytes;
		m_buf.resize(m_hunk_bytes);
		char meta[256] = {};
		uint32_t len = 0;
		if (chd_get_metadata(m_chd, CDROM_TRACK_METADATA2_TAG, 0, meta, sizeof(meta) - 1, &len, nullptr, nullptr) == CHDERR_NONE ||
			chd_get_metadata(m_chd, CDROM_TRACK_METADATA_TAG, 0, meta, sizeof(meta) - 1, &len, nullptr, nullptr) == CHDERR_NONE)
			m_track = meta;
		char codecs[64] = {};
		for (int i = 0; i < 4; i++)
		{
			const uint32_t c = h->compression[i];
			if (c == 0)
				continue;
			// v5: a four-letter code (zlib, lzma, cdlz...); v1-v4: a number (1 zlib, 2 zlib+, 3 A/V).
			char tag[16];
			const bool fourcc = ((c >> 24) & 0xff) >= 0x20 && ((c >> 16) & 0xff) >= 0x20 && ((c >> 8) & 0xff) >= 0x20 && (c & 0xff) >= 0x20;
			if (fourcc)
				std::snprintf(tag, sizeof(tag), "%c%c%c%c", static_cast<char>(c >> 24), static_cast<char>(c >> 16), static_cast<char>(c >> 8),
					static_cast<char>(c));
			else
				std::snprintf(tag, sizeof(tag), "#%u", c);
			std::snprintf(codecs + std::strlen(codecs), sizeof(codecs) - std::strlen(codecs), "%s%s", codecs[0] ? "," : "", tag);
		}
		char what[512];
		std::snprintf(what, sizeof(what), "v%u, %u-byte units, %u-byte hunks, %llu MB of data, codecs %s%s%s", h->version,
			h->unitbytes, h->hunkbytes, static_cast<unsigned long long>(h->logicalbytes >> 20), codecs[0] ? codecs : "none",
			m_track.empty() ? "" : ", track ", m_track.c_str());
		m_what = what;
		if (!Detect(h->unitbytes, m_track))
			m_what += ", no ISO 9660 primary volume descriptor";
		else if (m_unit != 2048)
			m_what += ", data " + std::to_string(m_layout.payload) + " bytes into each frame";
		return true;
	}

	// What the image is, for the log (vk-285-109): the header, the codecs, the first track, the data offset.
	const std::string& What() const { return m_what; }

	bool ReadBytes(uint64_t pos, void* buf, size_t len) override
	{
		uint8_t* p = static_cast<uint8_t*>(buf);
		while (len)
		{
			const uint64_t hunk = pos / m_hunk_bytes;
			const size_t in = static_cast<size_t>(pos % m_hunk_bytes);
			if (hunk > 0xffffffffull)
				return false;
			if (hunk != m_cached)
			{
				if (chd_read(m_chd, static_cast<uint32_t>(hunk), m_buf.data()) != CHDERR_NONE)
					return false;
				m_cached = hunk;
			}
			const size_t n = std::min<size_t>(len, m_hunk_bytes - in);
			std::memcpy(p, m_buf.data() + in, n);
			p += n;
			pos += n;
			len -= n;
		}
		return true;
	}

private:
	chd_file* m_chd = nullptr;
	uint32_t m_hunk_bytes = 0;
	uint64_t m_cached = ~0ull; // the hunk in m_buf
	std::vector<uint8_t> m_buf;
	std::string m_track; // the first track's metadata (CD images)
	std::string m_what;
};

// vk-285-113: a CSO (zlib blocks) or ZSO (LZ4 blocks) image. A 24-byte header ("CISO" or "ZISO", header size,
// total bytes, block size, version, index shift), then an index of one 32-bit offset per block and one more (the
// end): offset << shift, bit 31 set when the block is stored as it is. The blocks follow, each padded to the shift.
// PCSX2's own CsoFileReader plays the game; this reads the volume descriptor and SYSTEM.CNF for the shelf.
class CsoSectors final : public SectorReader
{
public:
	~CsoSectors() override
	{
		if (m_fd >= 0)
			close(m_fd);
	}

	bool Open(const std::string& path)
	{
		m_what.clear();
		m_fd = open(path.c_str(), O_RDONLY);
		if (m_fd < 0)
		{
			m_what = "can't open compressed image";
			return false;
		}
		struct stat st = {};
		const uint64_t file_bytes = (fstat(m_fd, &st) == 0 && st.st_size > 0) ? static_cast<uint64_t>(st.st_size) : 0;
		uint8_t h[24];
		if (!ReadAt(m_fd, 0, h, sizeof(h)))
		{
			m_what = "cso header truncated";
			return false;
		}
		m_lz4 = std::memcmp(h, "ZISO", 4) == 0;
		if (!m_lz4 && std::memcmp(h, "CISO", 4) != 0)
		{
			m_what = "not a CISO or ZISO header";
			return false;
		}
		const uint8_t ver = h[20];
		if (ver > 1)
		{
			m_what = "unsupported CSO version";
			return false;
		}
		m_total = Le32(h + 8) | (static_cast<uint64_t>(Le32(h + 12)) << 32);
		m_frame = Le32(h + 16);
		m_shift = h[21];
		if (m_frame < 2048 || m_frame > (1u << 20) || (m_frame & (m_frame - 1)) != 0)
		{
			m_what = "invalid CSO frame size";
			return false;
		}
		if (m_shift > 8)
		{
			m_what = "invalid CSO index alignment";
			return false;
		}
		if (m_total == 0)
		{
			m_what = "empty CSO disc";
			return false;
		}
		const uint64_t frames64 = (m_total + m_frame - 1) / m_frame;
		if (frames64 > 0x1fffffffULL || 24ULL + (frames64 + 1ULL) * 4ULL > file_bytes)
		{
			m_what = "cso index truncated";
			return false;
		}
		m_frames = static_cast<uint32_t>(frames64);
		m_out.resize(m_frame);
		m_in.resize(static_cast<size_t>(m_frame) * 2 + 4096);
		Detect();
		return true;
	}

	const std::string& What() const { return m_what; }

	bool ReadBytes(uint64_t pos, void* buf, size_t len) override
	{
		uint8_t* p = static_cast<uint8_t*>(buf);
		while (len)
		{
			const uint64_t frame = pos / m_frame;
			const size_t in = static_cast<size_t>(pos % m_frame);
			if (frame >= m_frames || !Load(static_cast<uint32_t>(frame)) || in >= m_out_len)
				return false;
			const size_t n = std::min<size_t>(len, m_out_len - in);
			std::memcpy(p, m_out.data() + in, n);
			p += n;
			pos += n;
			len -= n;
		}
		return true;
	}

private:
	// Frame `index` into m_out (m_out_len bytes: the last frame may be short).
	bool Load(uint32_t index)
	{
		if (index == m_cached)
			return true;
		uint8_t e[8];
		if (!ReadAt(m_fd, 24 + static_cast<uint64_t>(index) * 4, e, sizeof(e)))
			return false;
		const uint32_t a = Le32(e), b = Le32(e + 4);
		const bool stored = (a & 0x80000000u) != 0;
		const uint64_t begin = static_cast<uint64_t>(a & 0x7fffffffu) << m_shift;
		const uint64_t end = static_cast<uint64_t>(b & 0x7fffffffu) << m_shift;
		if (end <= begin || end - begin > m_in.size())
			return false;
		const size_t size = static_cast<size_t>(end - begin);
		const size_t want = static_cast<size_t>(std::min<uint64_t>(m_frame, m_total - static_cast<uint64_t>(index) * m_frame));
		if (!ReadAt(m_fd, begin, m_in.data(), size))
			return false;
		m_cached = ~0u;
		if (stored)
		{
			if (size < want)
				return false;
			std::memcpy(m_out.data(), m_in.data(), want);
			m_out_len = want;
		}
		else if (m_lz4)
		{
			// The block may be followed by padding: the partial call stops at `want` bytes of output.
			const int got = LZ4_decompress_safe_partial(reinterpret_cast<const char*>(m_in.data()), reinterpret_cast<char*>(m_out.data()),
				static_cast<int>(size), static_cast<int>(want), static_cast<int>(m_frame));
			if (got < static_cast<int>(want))
				return false;
			m_out_len = want;
		}
		else
		{
			z_stream z = {};
			if (inflateInit2(&z, -15) != Z_OK)
				return false;
			z.next_in = m_in.data();
			z.avail_in = static_cast<uInt>(size);
			z.next_out = m_out.data();
			z.avail_out = static_cast<uInt>(m_frame);
			const int rc = inflate(&z, Z_FINISH);
			const size_t got = z.total_out;
			inflateEnd(&z);
			if ((rc != Z_STREAM_END && rc != Z_BUF_ERROR) || got < want)
				return false;
			m_out_len = want;
		}
		m_cached = index;
		return true;
	}

	int m_fd = -1;
	bool m_lz4 = false;
	uint64_t m_total = 0; // the image's size when uncompressed
	uint32_t m_frame = 0; // bytes per block
	uint32_t m_frames = 0;
	uint8_t m_shift = 0;
	uint32_t m_cached = ~0u;
	size_t m_out_len = 0;
	std::vector<uint8_t> m_in, m_out;
	std::string m_what;
};

// "SLUS-21351" from SYSTEM.CNF's BOOT2 line, found in the root directory of the ISO 9660 file system.
std::string SerialFromDisc(SectorReader& disc)
{
	std::string serial;
	uint8_t pvd[2048];
	if (!disc.ReadPrimary(pvd))
		return serial;
	const uint8_t* root = pvd + 156;
	const uint32_t root_lba = Le32(root + 2);
	const uint32_t root_len = std::min<uint32_t>(Le32(root + 10), 64 * 2048);
	std::vector<uint8_t> dir(root_len);
	if (!root_len || !disc.Read(root_lba, dir.data(), dir.size()))
		return serial;
	for (size_t off = 0; off < dir.size();)
	{
		const uint8_t len = dir[off];
		if (len == 0)
		{
			off = (off / 2048 + 1) * 2048; // records don't cross sectors
			continue;
		}
		if (off + len > dir.size() || len < 34)
			break;
		const uint8_t name_len = dir[off + 32];
		std::string name(reinterpret_cast<const char*>(&dir[off + 33]), std::min<size_t>(name_len, len - 33));
		if (DiscIdentity::IsSystemCnf(name) && !(dir[off + 25] & 2))
		{
			const uint32_t lba = Le32(&dir[off + 2]);
			const uint32_t size = std::min<uint32_t>(Le32(&dir[off + 10]), 4096);
			std::string cnf(size, '\0');
			if (size && disc.Read(lba, cnf.data(), size))
				return DiscIdentity::PS2Serial(cnf);
			break;
		}
		off += len;
	}
	return serial;
}

// vk-285-108: a CHD's serial costs its map's decompression (tens of milliseconds for a DVD), so results
// (including failed/empty reads and their reason) are kept in a file keyed by "<path>\t<size>\t<mtime>"
// (a later line wins). 4-column lines (<path>\t<size>\t<mtime>\t<serial>) stay readable for compatibility;
// 5-column lines add "\t<reason>" so failed/empty reads are cached and inspected in a single open.
struct CachedSerial
{
	std::string serial;
	std::string reason;
};

// A missing parent, unavailable drive or old parser miss can be repaired
// without changing the child image's path, size or timestamp.
static bool CacheableSerial(const std::string& serial, const std::string& reason)
{
	if (!serial.empty())
		return DiscIdentity::Serial(serial) == serial;
	// Cache only structural errors. Missing dependencies, unsupported codecs,
	// memory pressure and I/O failures may all change between launches.
	return reason == "libchdr can't open it: invalid data" || reason == "libchdr can't open it: invalid file" ||
		reason == "no hunk or unit size in its header" || reason == "cso header truncated" ||
		reason == "cso index truncated" || reason == "not a CISO or ZISO header" ||
		reason == "invalid CSO frame size" || reason == "invalid CSO index alignment" || reason == "empty CSO disc";
}

std::mutex s_serial_mutex;
std::string s_serial_file;
bool s_serial_loaded = false;
std::unordered_map<std::string, CachedSerial> s_serials; // "<path>\t<size>\t<mtime>" -> {serial, reason}

std::string SanitizeCacheField(std::string s)
{
	for (char& c : s)
		if (c == '\t' || c == '\r' || c == '\n')
			c = ' ';
	return s;
}

std::string SerialKey(const std::string& path)
{
	if (path.find('\t') != std::string::npos || path.find('\n') != std::string::npos || path.find('\r') != std::string::npos)
		return {};
	struct stat st = {};
	if (stat(path.c_str(), &st) != 0)
		return {};
	return path + "\t" + std::to_string(static_cast<long long>(st.st_size)) + "\t" +
	       std::to_string(static_cast<long long>(st.st_mtime));
}

void LoadSerialsLocked()
{
	if (s_serial_loaded || s_serial_file.empty())
		return;
	s_serial_loaded = true;
	FILE* f = std::fopen(s_serial_file.c_str(), "rb");
	if (!f)
		return;
	char line[1024];
	while (std::fgets(line, sizeof(line), f))
	{
		std::string l = line;
		while (!l.empty() && (l.back() == '\n' || l.back() == '\r'))
			l.pop_back();
		const size_t t1 = l.find('\t');
		if (t1 == std::string::npos || t1 == 0)
			continue;
		const size_t t2 = l.find('\t', t1 + 1);
		if (t2 == std::string::npos)
			continue;
		const size_t t3 = l.find('\t', t2 + 1);
		if (t3 == std::string::npos)
			continue;
		const std::string key = l.substr(0, t3);
		const size_t t4 = l.find('\t', t3 + 1);
		CachedSerial record;
		record.serial = l.substr(t3 + 1, t4 - (t3 + 1));
		if (t4 != std::string::npos)
			record.reason = l.substr(t4 + 1);
		if (CacheableSerial(record.serial, record.reason))
			s_serials[key] = std::move(record);
		else
			s_serials.erase(key);
	}
	std::fclose(f);
}

std::string ChdSerial(const std::string& path, std::string* reason)
{
	const std::string key = SerialKey(path);
	if (!key.empty())
	{
		std::lock_guard<std::mutex> lock(s_serial_mutex);
		LoadSerialsLocked();
		const auto it = s_serials.find(key);
		if (it != s_serials.end())
		{
			if (reason)
				*reason = it->second.reason;
			return it->second.serial;
		}
	}
	std::string serial;
	std::string detail;
	if (HasExtension(path.c_str(), ".chd"))
	{
		ChdSectors disc;
		if (disc.Open(path))
			serial = SerialFromDisc(disc);
		detail = SanitizeCacheField(disc.What());
	}
	else
	{
		CsoSectors disc; // vk-285-113
		if (disc.Open(path))
			serial = SerialFromDisc(disc);
		detail = SanitizeCacheField(disc.What());
	}
	if (!key.empty() && CacheableSerial(serial, detail))
	{
		std::lock_guard<std::mutex> lock(s_serial_mutex);
		s_serials[key] = {serial, detail};
		if (!s_serial_file.empty())
		{
			const size_t slash = s_serial_file.rfind('/');
			if (slash != std::string::npos)
				mkdir(s_serial_file.substr(0, slash).c_str(), 0777);
			if (FILE* f = std::fopen(s_serial_file.c_str(), "ab"))
			{
				const std::string line = (!serial.empty() && detail.empty())
					? (key + "\t" + serial + "\n")
					: (key + "\t" + serial + "\t" + detail + "\n");
				std::fwrite(line.data(), 1, line.size(), f);
				std::fclose(f);
			}
		}
	}
	if (reason)
		*reason = detail;
	return serial;
}
} // namespace

std::string DescribeImage(const std::string& image_path)
{
	if (HasExtension(image_path.c_str(), ".chd"))
	{
		ChdSectors disc;
		disc.Open(image_path);
		return disc.What();
	}
	if (HasExtension(image_path.c_str(), ".cso") || HasExtension(image_path.c_str(), ".zso"))
	{
		CsoSectors disc;
		disc.Open(image_path);
		return disc.What();
	}
	return {};
}

std::string FormatImageProblem(const std::string& reason, bool* can_launch)
{
	if (can_launch)
		*can_launch = true;
	if (reason.empty())
		return {};
	const std::string cant_open = "libchdr can't open it: ";
	if (reason.rfind(cant_open, 0) == 0)
	{
		if (can_launch)
			*can_launch = false;
		const std::string detail = Lower(reason.substr(cant_open.size()));
		if (detail.find("parent") != std::string::npos)
			return "This CHD needs its parent file in the same folder.";
		if (detail.find("unsupported format") != std::string::npos || detail.find("unsupported chd version") != std::string::npos)
			return "This CHD uses a compression or version Caliza cannot read.";
		if (detail.find("out of memory") != std::string::npos)
			return "Not enough memory to open this CHD.";
		if (detail.find("invalid data") != std::string::npos || detail.find("invalid file") != std::string::npos ||
			detail.find("read error") != std::string::npos || detail.find("decompression error") != std::string::npos ||
			detail.find("codec error") != std::string::npos)
			return "This CHD is cut short or damaged.";
		return "This CHD could not be opened (" + reason.substr(cant_open.size()) + ").";
	}
	if (reason == "no hunk or unit size in its header")
	{
		if (can_launch)
			*can_launch = false;
		return "This CHD is cut short or damaged.";
	}
	if (reason == "cso header truncated" || reason == "cso index truncated")
	{
		if (can_launch)
			*can_launch = false;
		return "This CSO/ZSO file is cut short or damaged.";
	}
	if (reason == "not a CISO or ZISO header")
	{
		if (can_launch)
			*can_launch = false;
		return "This file has a bad CSO/ZSO header.";
	}
	if (reason == "unsupported CSO version")
	{
		if (can_launch)
			*can_launch = false;
		return "This CSO/ZSO uses an unsupported version (only v1 is supported).";
	}
	if (reason == "invalid CSO frame size")
	{
		if (can_launch)
			*can_launch = false;
		return "This CSO/ZSO header has an invalid frame size.";
	}
	if (reason == "invalid CSO index alignment")
	{
		if (can_launch)
			*can_launch = false;
		return "This CSO/ZSO header has an invalid index alignment.";
	}
	if (reason == "empty CSO disc")
	{
		if (can_launch)
			*can_launch = false;
		return "This CSO/ZSO header reports an empty disc.";
	}
	if (reason == "can't open compressed image")
	{
		if (can_launch)
			*can_launch = false;
		return "This compressed image could not be opened.";
	}
	return {};
}

static bool IsRawDiscName(const char* name)
{
	return HasExtension(name, ".bin") || HasExtension(name, ".img") || HasExtension(name, ".mdf");
}

bool IsDiscImageName(const char* name)
{
	return HasExtension(name, ".iso") || HasExtension(name, ".chd") || HasExtension(name, ".cso") || HasExtension(name, ".zso") ||
		   IsRawDiscName(name) || IsElfName(name);
}

bool IsElfName(const char* name)
{
	return HasExtension(name, ".elf"); // 2026-10-08: a PS2 executable (homebrew, a patched game's executable)
}

void SetSerialCacheFile(const std::string& path)
{
	std::lock_guard<std::mutex> lock(s_serial_mutex);
	if (path == s_serial_file)
		return;
	s_serial_file = path;
	s_serial_loaded = false;
	s_serials.clear();
}

bool LookupCachedSerial(const std::string& image_path, std::string& serial, std::string* reason)
{
	serial.clear();
	if (reason)
		reason->clear();
	struct stat st = {};
	if (stat(image_path.c_str(), &st) != 0)
		return false;
	const std::string key =
		image_path + '\t' + std::to_string(static_cast<long long>(st.st_size)) + '\t' + std::to_string(static_cast<long long>(st.st_mtime));
	std::lock_guard<std::mutex> lock(s_serial_mutex);
	LoadSerialsLocked();
	const auto it = s_serials.find(key);
	if (it == s_serials.end())
		return false;
	serial = it->second.serial;
	if (reason)
		*reason = it->second.reason;
	return true;
}

std::string ReadSerial(const std::string& image_path, std::string* reason)
{
	if (reason)
		reason->clear();
	if (HasExtension(image_path.c_str(), ".chd") || HasExtension(image_path.c_str(), ".cso") || HasExtension(image_path.c_str(), ".zso"))
		return ChdSerial(image_path, reason); // vk-285-113: the compressed formats keep their serials in the cache file
	const int fd = open(image_path.c_str(), O_RDONLY);
	if (fd < 0)
		return {};
	IsoSectors disc(fd);
	disc.Detect(); // 2026-10-08: a raw .bin/.img's sector layout
	const std::string serial = SerialFromDisc(disc);
	close(fd);
	return serial;
}

// Read ISO9660 files without touching the emulator's global CDVD state. (AI-assisted)
bool ReadAchievementExecutable(const std::string& path, std::string& name, std::vector<uint8_t>& bytes)
{
	name.clear();
	bytes.clear();
	auto read = [&](SectorReader& disc) {
		uint8_t pvd[2048];
		if (!disc.ReadPrimary(pvd))
			return false;
		const uint32_t root_lba = Le32(pvd + 158), root_size = Le32(pvd + 166);
		auto find = [&](uint32_t directory, uint32_t length, const std::string& wanted,
						uint32_t& lba, uint32_t& size, bool& is_dir) {
			if (!length || length > 1024 * 1024)
				return false;
			std::vector<uint8_t> data(length);
			if (!disc.Read(directory, data.data(), data.size()))
				return false;
			for (size_t off = 0; off < data.size();)
			{
				const unsigned n = data[off];
				if (!n)
				{
					off = (off / 2048 + 1) * 2048;
					continue;
				}
				if (n < 34 || off + n > data.size() || data[off + 32] > n - 33)
					return false;
				std::string entry(reinterpret_cast<const char*>(data.data() + off + 33), data[off + 32]);
				const auto version = entry.find(';');
				if (version != std::string::npos)
					entry.resize(version);
				if (Lower(entry) == Lower(wanted))
				{
					// Multi-extent executables require a different reader; don't hash partial data.
					if (data[off + 25] & 0x80)
						return false;
					lba = Le32(data.data() + off + 2);
					size = Le32(data.data() + off + 10);
					is_dir = (data[off + 25] & 2) != 0;
					return true;
				}
				off += n;
			}
			return false;
		};
		uint32_t lba = 0, size = 0;
		bool directory = false;
		if (!find(root_lba, root_size, "SYSTEM.CNF", lba, size, directory) || directory || !size || size > 4096)
			return false;
		std::string cnf(size, '\0');
		if (!disc.Read(lba, cnf.data(), size))
			return false;
		const auto boot = DiscIdentity::Parse(cnf);
		const auto colon = boot.executable.find(':');
		if (!boot.ps2 || colon == std::string::npos)
			return false;
		size_t start = colon + 1;
		while (start < boot.executable.size() && (boot.executable[start] == '\\' || boot.executable[start] == '/'))
			++start;
		const auto end = boot.executable.find(';', start);
		std::string executable = Trim(boot.executable.substr(start, end - start));
		std::replace(executable.begin(), executable.end(), '\\', '/');
		if (executable.empty())
			return false;
		uint32_t dir_lba = root_lba, dir_size = root_size;
		size_t part = 0;
		for (;;)
		{
			const auto slash = executable.find('/', part);
			const auto component = executable.substr(part, slash - part);
			if (component.empty() || component == "." || component == ".." ||
				!find(dir_lba, dir_size, component, lba, size, directory))
				return false;
			if (slash == std::string::npos)
			{
				if (directory || !size)
					return false;
				bytes.resize(std::min<uint32_t>(size, 64 * 1024 * 1024));
				if (!disc.Read(lba, bytes.data(), bytes.size()))
				{
					bytes.clear();
					return false;
				}
				name = component;
				return true;
			}
			if (!directory)
				return false;
			dir_lba = lba;
			dir_size = size;
			part = slash + 1;
		}
	};
	if (HasExtension(path.c_str(), ".chd"))
	{
		ChdSectors disc;
		return disc.Open(path) && read(disc);
	}
	if (HasExtension(path.c_str(), ".cso") || HasExtension(path.c_str(), ".zso"))
	{
		CsoSectors disc;
		return disc.Open(path) && read(disc);
	}
	const int fd = open(path.c_str(), O_RDONLY);
	if (fd < 0)
		return false;
	IsoSectors disc(fd);
	disc.Detect(); // 2026-10-08: a raw .bin/.img's sector layout
	const bool ok = read(disc);
	close(fd);
	return ok;
}

void MakeTitle(const std::string& stem, std::string& title, std::string& region, std::string& extra)
{
	std::string base = stem;
	std::vector<std::string> groups;
	// Bracketed groups at the end: "(USA) (En,Ja)" or "[!]".
	for (;;)
	{
		const std::string t = Trim(base);
		if (t.empty() || (t.back() != ')' && t.back() != ']'))
		{
			base = t;
			break;
		}
		const char open = t.back() == ')' ? '(' : '[';
		const size_t o = t.rfind(open);
		if (o == std::string::npos || o == 0)
		{
			base = t;
			break;
		}
		groups.insert(groups.begin(), t.substr(o + 1, t.size() - o - 2));
		base = t.substr(0, o);
	}
	region.clear();
	extra.clear();
	for (const std::string& g : groups)
	{
		bool is_region = false;
		for (const char* r : kRegions)
			if (g.find(r) == 0)
				is_region = true;
		if (is_region && region.empty())
			region = g;
		else
			extra += (extra.empty() ? "" : ", ") + g;
	}
	// "Lord of the Rings, The - The Two Towers" -> "The Lord of the Rings - The Two Towers".
	const size_t dash = base.find(" - ");
	std::string first = dash == std::string::npos ? base : base.substr(0, dash);
	std::string rest = dash == std::string::npos ? std::string() : base.substr(dash + 3);
	for (const char* art : {", The", ", A", ", An"})
	{
		const size_t al = std::strlen(art);
		if (first.size() > al && first.compare(first.size() - al, al, art) == 0)
		{
			first = std::string(art + 2) + " " + first.substr(0, first.size() - al);
			break;
		}
	}
	// The first " - " is a subtitle's colon; later ones stay.
	title = rest.empty() ? first : first + ": " + rest;
	if (title.empty())
		title = stem;
}

namespace
{
// vk-285-113: the game database's entries, serial -> English name (name-en, else name) and region.
struct DbEntry
{
	std::string name;
	std::string region; // PCSX2's "NTSC-U", "PAL-E", ...
	std::vector<std::pair<std::string, int>> hw_fixes; // 2026-10-08: gsHWFixes ("nativeScaling" -> 3), in the file's order
};
std::mutex s_db_mutex;
std::string s_db_file;
std::string s_packaged_db_file;
bool s_db_loaded = false;
std::unordered_map<std::string, DbEntry> s_db;

// The value of a `key: "text"` line's double-quoted scalar (GameIndex.yaml has no escapes), or a bare one up to " #".
std::string YamlValue(const char* p, const char* end)
{
	while (p < end && (*p == ' ' || *p == '\t'))
		p++;
	if (p < end && *p == '"')
	{
		p++;
		const char* q = p;
		while (q < end && *q != '"')
			q++;
		return std::string(p, q);
	}
	const char* q = p;
	while (q < end && !(*q == '#' && q > p && q[-1] == ' '))
		q++;
	while (q > p && (q[-1] == ' ' || q[-1] == '\r'))
		q--;
	return std::string(p, q);
}

void ReadDbLocked(const std::string& path)
{
	FILE* f = std::fopen(path.c_str(), "rb");
	if (!f)
		return;
	std::string text;
	// On the heap, not the stack: this runs on the settings page's server thread too (/api/games), and a 64 KB array
	// there overflowed its stack and ended the app the first time the page opened (vk-285-113).
	std::vector<char> buf(65536);
	size_t n;
	while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0)
		text.append(buf.data(), n);
	const bool failed = std::ferror(f) != 0;
	std::fclose(f);
	if (failed)
		return;
	std::string serial, name, name_en, region, section, hw_anchor;
	std::vector<std::pair<std::string, int>> hw_fixes;
	// The game VM resolves YAML aliases with ryml. The small settings reader
	// must also inherit the numeric fixes when manual overrides are seeded.
	std::unordered_map<std::string, decltype(hw_fixes)> hw_groups;
	const auto inherit = [&](const std::string& reference) {
		const auto group = hw_groups.find(reference.substr(1));
		if (group == hw_groups.end())
			return;
		for (const auto& fix : group->second)
			if (std::none_of(hw_fixes.begin(), hw_fixes.end(), [&](const auto& f) { return f.first == fix.first; }))
				hw_fixes.push_back(fix);
	};
	const auto flush = [&]() {
		if (!hw_anchor.empty())
			hw_groups[hw_anchor] = hw_fixes;
		hw_anchor.clear();
		if (!serial.empty() && !(name_en.empty() && name.empty()))
			s_db.emplace(Lower(serial), DbEntry{name_en.empty() ? name : name_en, region, std::move(hw_fixes)});
		serial.clear();
		name.clear();
		name_en.clear();
		region.clear();
		section.clear();
		hw_fixes.clear();
	};
	const char* p = text.data();
	const char* const end = p + text.size();
	while (p < end)
	{
		const char* eol = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end - p)));
		if (!eol)
			eol = end;
		if (p < eol && *p != ' ' && *p != '#' && *p != '\r' && *p != '\t')
		{
			// "SLUS-20552:" (maybe followed by a comment) starts an entry.
			const char* colon = static_cast<const char*>(std::memchr(p, ':', static_cast<size_t>(eol - p)));
			flush();
			if (colon && colon > p)
				serial.assign(p, colon);
		}
		else if (!serial.empty())
		{
			const char* q = p;
			while (q < eol && *q == ' ')
				q++;
			const auto is_key = [&](const char* key) {
				const size_t kl = std::strlen(key);
				return static_cast<size_t>(eol - q) > kl && std::memcmp(q, key, kl) == 0;
			};
			// 2026-10-08: the entry's own keys are 2 spaces in ("  gsHWFixes:"); a section's are 4 ("    nativeScaling: 3").
			const long indent = q - p;
			const char* colon = (q != eol && *q != '#') ?
				static_cast<const char*>(std::memchr(q, ':', static_cast<size_t>(eol - q))) : nullptr;
			if (indent == 2 && colon)
			{
				section.assign(q, colon);
				if (section == "gsHWFixes")
				{
					const auto value = YamlValue(colon + 1, eol);
					if (value.size() > 1 && value.front() == '&')
						hw_anchor = value.substr(1);
					else if (value.size() > 1 && value.front() == '*')
						inherit(value);
				}
			}
			else if (indent == 4 && colon && colon > q && section == "gsHWFixes")
			{
				// "autoFlush: 1 # Fixes effects." (a fix without a value is 1, as GameDatabase.cpp reads it). The few with a
				// function's name for a value (getSkipCount: "GSC_..."), which manual fixes don't touch, are left out.
				const std::string value = YamlValue(colon + 1, eol);
				std::string key(q, colon);
				if (key == "rewriteLargeSTCoords")
					key = "rewriteLargeST";
				if (key == "<<" && value.size() > 1 && value.front() == '*')
					inherit(value);
				char* stop = nullptr;
				const long v = value.empty() ? 1 : std::strtol(value.c_str(), &stop, 10);
				if (value.empty() || (stop && *stop == '\0'))
				{
					auto it = std::find_if(hw_fixes.begin(), hw_fixes.end(), [&](const auto& f) { return f.first == key; });
					if (it == hw_fixes.end())
						hw_fixes.emplace_back(key, static_cast<int>(v));
					else
						it->second = static_cast<int>(v);
				}
			}
			if (is_key("name-en:"))
				name_en = YamlValue(q + 8, eol);
			else if (is_key("name-sort:"))
			{
			}
			else if (is_key("name:"))
				name = YamlValue(q + 5, eol);
			else if (is_key("region:"))
				region = YamlValue(q + 7, eol);
		}
		p = eol == end ? end : eol + 1;
	}
	flush();
}

void LoadDbLocked()
{
	if (s_db_loaded || s_db_file.empty())
		return;
	s_db_loaded = true;
	ReadDbLocked(s_db_file);
	if (!s_packaged_db_file.empty() && s_db_file != s_packaged_db_file)
		ReadDbLocked(s_packaged_db_file);
	for (const auto& alias : GameDatabaseAliases::Orbis)
	{
		const auto base = s_db.find(Lower(alias.from));
		if (base != s_db.end())
			s_db.emplace(Lower(alias.serial), DbEntry{alias.name, base->second.region, base->second.hw_fixes});
	}
}

// The shelf's region word for the database's region code ("" when it doesn't say).
const char* DbRegion(const std::string& r)
{
	if (r == "NTSC-U")
		return "USA";
	if (r == "NTSC-J")
		return "Japan";
	if (r == "NTSC-K")
		return "Korea";
	if (r == "NTSC-C")
		return "China";
	if (r == "PAL-A")
		return "Australia";
	if (r == "PAL-F")
		return "France";
	if (r == "PAL-G")
		return "Germany";
	if (r == "PAL-I")
		return "Italy";
	if (r == "PAL-S")
		return "Spain";
	if (r == "PAL-R")
		return "Russia";
	if (r.compare(0, 4, "PAL-") == 0 && r != "PAL-Unk")
		return "Europe"; // PAL-E, PAL-M5 (multi-language), ...
	return "";
}

// A title to compare: letters and digits only, lower case, "&" as "and"; kana, kanji and Hangul bytes stay as they are.
std::string CompareForm(const std::string& s)
{
	std::string out;
	for (const char ch : s)
	{
		const unsigned char c = static_cast<unsigned char>(ch);
		if (c == '&')
			out += "and";
		else if (std::isalnum(c))
			out += static_cast<char>(std::tolower(c));
		else if (c >= 0x80)
			out += ch;
	}
	return out;
}

// Whether a title has Japanese, Chinese or Korean letters (UTF-8 lead bytes 0xE3-0xED), which the shelf's font may lack.
bool HasCjk(const std::string& s)
{
	for (const char ch : s)
	{
		const unsigned char c = static_cast<unsigned char>(ch);
		if (c >= 0xE3 && c <= 0xED)
			return true;
	}
	return false;
}
} // namespace

void SetGameDbFile(const std::string& path, const std::string& packaged)
{
	std::lock_guard<std::mutex> lock(s_db_mutex);
	std::string fallback = packaged;
#ifdef ORBIS_PS4
	if (fallback.empty())
		fallback = "/app0/resources/GameIndex.yaml";
#endif
	if (path == s_db_file && fallback == s_packaged_db_file)
		return;
	s_db_file = path;
	s_packaged_db_file = std::move(fallback);
	s_db_loaded = false;
	s_db.clear();
}

bool ApplyGameDbTitle(GameInfo& g)
{
	if (g.serial.empty())
		return false;
	DbEntry entry;
	{
		std::lock_guard<std::mutex> lock(s_db_mutex);
		LoadDbLocked();
		const auto it = s_db.find(Lower(g.serial));
		if (it == s_db.end())
			return false;
		entry = it->second;
	}
	std::string title, region, extra;
	MakeTitle(entry.name, title, region, extra);
	if (g.region.empty())
		g.region = DbRegion(entry.region);
	const std::string db_form = CompareForm(title);
	if (db_form.empty() || CompareForm(g.title).find(db_form) != std::string::npos)
		return false; // the file's name already holds the game's
	if (HasCjk(title) && !HasCjk(g.title))
		return false; // only a Japanese name known: the file's Latin one reads better on the shelf
	g.title = title;
	if (g.extra.empty())
		g.extra = extra;
	return true;
}

std::vector<std::pair<std::string, int>> GameDbHwFixes(const std::string& serial)
{
	if (serial.empty())
		return {};
	std::lock_guard<std::mutex> lock(s_db_mutex);
	LoadDbLocked();
	const auto it = s_db.find(Lower(serial));
	return it == s_db.end() ? std::vector<std::pair<std::string, int>>() : it->second.hw_fixes;
}

void SortGames(std::vector<GameInfo>& games)
{
	std::sort(games.begin(), games.end(), [](const GameInfo& a, const GameInfo& b) {
		const std::string la = Lower(a.title), lb = Lower(b.title);
		return la != lb ? la < lb : a.file < b.file;
	});
}

namespace
{
// vk-285-115 (AI-assisted): the disc images one folder down too ("games/Ratchet & Clank (USA)/Ratchet & Clank.iso", a
// USB drive's PS2/ or ISO/ folder). 1.50's logs: 29 consoles never found a game ("0 disc image(s), 0 on USB" on
// every start), most with a USB drive that had files but no image at its root. PCSX2's own folders are skipped.
// The walk continues 32 levels down, the same limit as the companion panel.
bool SkipSubfolder(const char* name)
{
	if (name[0] == '.' || name[0] == '$')
		return true;
	static const char* const kSkip[] = {"bios", "cache", "cheats", "cheats_ws", "covers", "flags", "inputprofiles", "lang",
		"logs", "memcards", "patches", "resources", "settings", "snaps", "sstates", "savestates", "textures", "videos",
		"System Volume Information", "LOST.DIR"};
	for (const char* skip : kSkip)
	{
		if (Lower(name) == Lower(skip))
			return true;
	}
	return false;
}

void ScanDir(const std::string& dir, std::vector<GameInfo>& games, std::vector<std::string>* subdirs)
{
	DIR* d = opendir(dir.c_str());
	if (!d)
		return;
	while (const dirent* e = readdir(d))
	{
		if (!IsDiscImageName(e->d_name))
		{
			if (subdirs && !SkipSubfolder(e->d_name))
			{
				bool is_dir = e->d_type == DT_DIR;
				if (e->d_type == DT_UNKNOWN)
				{
					struct stat st = {};
					is_dir = stat((dir + "/" + e->d_name).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
				}
				if (is_dir)
					subdirs->emplace_back(e->d_name);
			}
			continue;
		}
		const std::string file = e->d_name;
		if (std::any_of(games.begin(), games.end(), [&](const GameInfo& g) { return g.file == file; }))
			continue;
		GameInfo g;
		g.path = dir + "/" + file;
		struct stat st = {};
		if (stat(g.path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		// 2026-10-08: an .elf is listed when it is one (its first bytes "\x7fELF"): homebrew, or a game's executable that runs
		// with a disc (the sheet's Disc image row; main-boot.cpp boots it as PCSX2 boots an ELF).
		if (IsElfName(file.c_str()))
		{
			char magic[4] = {};
			const int fd = open(g.path.c_str(), O_RDONLY);
			const bool elf = fd >= 0 && read(fd, magic, sizeof(magic)) == 4 && std::memcmp(magic, "\x7f" "ELF", 4) == 0;
			if (fd >= 0)
				close(fd);
			if (!elf)
				continue;
		}
		// 2026-10-08: a .bin or .img under 16 MB is no PS2 disc (a BIOS dump, a memory card), and one without an ISO 9660
		// volume in any sector layout is no data disc (the audio tracks of a .cue/.bin set, "Game (Track 2).bin"): not listed.
		if (IsRawDiscName(file.c_str()))
		{
			if (st.st_size < (16LL << 20))
				continue;
			const int fd = open(g.path.c_str(), O_RDONLY);
			if (fd < 0)
				continue;
			IsoSectors disc(fd);
			const bool data_disc = disc.Detect();
			close(fd);
			if (!data_disc)
				continue;
		}
		g.file = file;
		g.stem = file.substr(0, file.size() - 4);
		g.bytes = static_cast<uint64_t>(st.st_size);
		MakeTitle(g.stem, g.title, g.region, g.extra);
		games.push_back(g);
	}
	closedir(d);
}
} // namespace

std::vector<GameInfo> ScanGames(const std::vector<std::string>& dirs)
{
	std::vector<GameInfo> games;
	std::unordered_set<std::string> visited_dirs;
	// Root plus 32 levels of subfolders, matching StorageBackend.
	constexpr int kMaxDepth = 32;
	struct Pending
	{
		std::string path;
		int depth;
	};
	std::vector<Pending> pending;
	for (auto it = dirs.rbegin(); it != dirs.rend(); ++it)
		pending.push_back({*it, 0});
	while (!pending.empty())
	{
		const Pending current = std::move(pending.back());
		pending.pop_back();
		if (!visited_dirs.insert(current.path).second)
			continue;
		std::vector<std::string> subdirs;
		ScanDir(current.path, games, current.depth < kMaxDepth ? &subdirs : nullptr);
		std::sort(subdirs.begin(), subdirs.end());
		for (auto it = subdirs.rbegin(); it != subdirs.rend(); ++it)
			pending.push_back({current.path + "/" + *it, current.depth + 1});
	}
	SortGames(games);
	return games;
}

namespace
{
// The value of `key=` in a settings file (the last one wins), or empty.
std::string IniValue(const std::string& path, const char* key)
{
	std::string value;
	FILE* f = std::fopen(path.c_str(), "r");
	if (!f)
		return value;
	char line[512];
	const size_t kl = std::strlen(key);
	while (std::fgets(line, sizeof(line), f))
	{
		std::string l = Trim(line);
		if (l.compare(0, kl, key) == 0 && l.size() > kl && l[kl] == '=')
			value = Trim(l.substr(kl + 1));
	}
	std::fclose(f);
	return value;
}

bool IniHasLine(const std::string& path, const char* line_text)
{
	FILE* f = std::fopen(path.c_str(), "r");
	if (!f)
		return false;
	char line[512];
	bool found = false;
	while (!found && std::fgets(line, sizeof(line), f))
		found = Lower(Trim(line)) == Lower(line_text);
	std::fclose(f);
	return found;
}

bool FileHas(const std::string& path, const char* text)
{
	FILE* f = std::fopen(path.c_str(), "r");
	if (!f)
		return false;
	std::string all;
	char buf[4096];
	size_t n;
	while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 && all.size() < (1u << 20))
		all.append(buf, n);
	std::fclose(f);
	return all.find(text) != std::string::npos;
}
} // namespace

std::string GameSettingsPath(const std::string& settings_dir, const std::string& serial, const std::string& stem)
{
	std::string safe_serial;
	size_t begin = 0;
	while (begin < serial.size() && std::isspace(static_cast<unsigned char>(serial[begin])))
		++begin;
	size_t end = serial.size();
	while (end > begin && std::isspace(static_cast<unsigned char>(serial[end - 1])))
		--end;
	bool valid = (end > begin);
	for (size_t i = begin; i < end && valid; ++i)
	{
		const unsigned char c = static_cast<unsigned char>(serial[i]);
		if (std::isalnum(c) || c == '-' || c == '_')
			safe_serial.push_back(static_cast<char>(std::toupper(c)));
		else
			valid = false;
	}
	if (!valid)
		safe_serial.clear();

	const std::string stem_path = settings_dir + "/" + stem + ".ini";
	if (safe_serial.empty())
		return stem_path;

	const std::string serial_path = settings_dir + "/" + safe_serial + ".ini";
	if (access(serial_path.c_str(), F_OK) == 0)
		return serial_path;
	if (!stem.empty() && access(stem_path.c_str(), F_OK) == 0)
		return stem_path;
	return serial_path;
}

void ReadBadges(GameInfo& g, const std::string& settings_dir, const std::string& gs_ini, const std::string& patches_dir)
{
	g.badges.clear();
	const std::string ini = GameSettingsPath(settings_dir, g.serial, g.stem);
	g.hidden = IniValue(ini, "Caliza/HideGame") == "true"; // vk-285-137: the game's own file only, never gs.ini
	std::string scale = IniValue(ini, "upscale_multiplier");
	if (scale.empty())
		scale = IniValue(gs_ini, "upscale_multiplier");
	if (!scale.empty() && scale != "1")
		g.badges.push_back(scale + "x");
	bool widescreen = false;
	if (!g.serial.empty() && IniValue(gs_ini, "EmuCore/EnableWideScreenPatches") == "true")
	{
		if (DIR* d = opendir(patches_dir.c_str()))
		{
			while (const dirent* e = readdir(d))
				if (std::strncmp(e->d_name, g.serial.c_str(), g.serial.size()) == 0 &&
					FileHas(patches_dir + "/" + e->d_name, "[Widescreen 16:9]"))
					widescreen = true;
			closedir(d);
		}
	}
	if (widescreen)
		g.badges.push_back("16:9");
	if (IniHasLine(ini, "Patches/Enable=60 FPS"))
		g.badges.push_back("60 FPS");
}

bool ShowHiddenGames(const std::string& gs_ini)
{
	return IniValue(gs_ini, "Caliza/ShowHiddenGames") == "true";
}

// vk-285-139 (AI-assisted; swordpdf: "multi-disc and disc-change support"). Needs proper testing on the console.
int DiscNumber(const std::string& name, std::string* rest)
{
	std::string stem = name;
	const size_t dot = stem.rfind('.');
	if (dot != std::string::npos && dot > 0)
		stem.erase(dot);
	const std::string low = Lower(stem);
	int n = 0;
	size_t at = std::string::npos, end = 0;
	for (size_t p = low.find("(disc"); p != std::string::npos; p = low.find("(disc", p + 1))
	{
		size_t q = p + 5;
		while (q < low.size() && low[q] == ' ')
			q++;
		size_t d = q;
		while (d < low.size() && std::isdigit(static_cast<unsigned char>(low[d])))
			d++;
		if (d == q || d - q > 2)
			continue;
		size_t e = d;
		if (low.compare(e, 4, " of ") == 0)
		{
			e += 4;
			const size_t m = e;
			while (e < low.size() && std::isdigit(static_cast<unsigned char>(low[e])))
				e++;
			if (e == m)
				continue;
		}
		if (e >= low.size() || low[e] != ')')
			continue;
		n = std::atoi(low.c_str() + q);
		at = p;
		end = e + 1;
		break;
	}
	if (rest)
	{
		std::string r = at == std::string::npos ? low : low.substr(0, at) + low.substr(end);
		std::string out;
		for (char c : r) // the space either side of the tag counts once
			if (!(c == ' ' && !out.empty() && out.back() == ' '))
				out += c;
		*rest = Trim(out);
	}
	return n;
}

std::vector<std::string> DiscSet(const std::string& path)
{
	const size_t slash = path.rfind('/');
	const std::string dir = slash == std::string::npos ? std::string(".") : path.substr(0, slash);
	const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
	auto is_file = [](const std::string& p) {
		struct stat st = {};
		return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
	};
	std::vector<std::string> m3us, images;
	if (DIR* d = opendir(dir.c_str()))
	{
		while (const dirent* e = readdir(d))
		{
			if (e->d_name[0] == '.')
				continue;
			if (HasExtension(e->d_name, ".m3u"))
				m3us.emplace_back(e->d_name);
			else if (IsDiscImageName(e->d_name) && !IsElfName(e->d_name))
				images.emplace_back(e->d_name);
		}
		closedir(d);
	}
	std::sort(m3us.begin(), m3us.end());
	for (const std::string& m : m3us)
	{
		FILE* f = std::fopen((dir + "/" + m).c_str(), "r");
		if (!f)
			continue;
		std::vector<std::string> list;
		bool lists_this = false;
		char line[1024];
		while (std::fgets(line, sizeof(line), f))
		{
			std::string l = Trim(line);
			if (l.empty() || l[0] == '#')
				continue;
			const std::string p = l[0] == '/' ? l : dir + "/" + l;
			if (!is_file(p))
				continue;
			lists_this = lists_this || p == path || l == name;
			list.push_back(p);
		}
		std::fclose(f);
		if (lists_this && list.size() > 1)
			return list;
	}
	std::string key;
	if (DiscNumber(name, &key) == 0)
		return {path};
	std::vector<std::pair<int, std::string>> found;
	for (const std::string& img : images)
	{
		std::string k;
		const int n = DiscNumber(img, &k);
		if (n > 0 && k == key && std::none_of(found.begin(), found.end(), [n](const auto& x) { return x.first == n; }))
			found.emplace_back(n, img == name ? path : dir + "/" + img);
	}
	std::sort(found.begin(), found.end());
	std::vector<std::string> out;
	for (const auto& f : found)
		out.push_back(f.second);
	if (std::find(out.begin(), out.end(), path) == out.end())
		out.insert(out.begin(), path);
	return out;
}
} // namespace fe
