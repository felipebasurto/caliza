// SPDX-License-Identifier: GPL-3.0-or-later
// Run the production image API, decompressor thread and ISO9660 reader without a VM.
#include "CDVD/CDVDcommon.h"
#include "CDVD/DiscChange.h"
#include "CDVD/DiscIdentity.h"
#include "CDVD/IsoReader.h"
#include "Elfheader.h"
#include "Host.h"
#include "common/Console.h"
#include "common/Error.h"
#include "common/Threading.h"
#include "ps5/frontend/fe_games.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <pthread.h>
#include <string>
#include <vector>

// Only the platform and logging boundaries are replaced.
const CDVD_API CDVDapi_Disc = {}; // Orbis has no physical drive backend.
ConsoleLogWriter<LOGLEVEL_INFO> Console;
ConsoleLogWriter<LOGLEVEL_DEV> DevCon;
LOGLEVEL Log::GetMaxLevel() { return LOGLEVEL_ERROR; }
void Log::Write(LOGLEVEL, ConsoleColors, std::string_view) {}
void Log::Writef(LOGLEVEL, ConsoleColors, const char*, ...) {}
void Log::Writev(LOGLEVEL, ConsoleColors, const char*, va_list) {}
void Log::WriteFmtArgs(LOGLEVEL, ConsoleColors, fmt::string_view, fmt::format_args) {}
void pxOnAssertFail(const char*, int, const char*, const char*) { std::abort(); }
void Threading::SetNameOfCurrentThread(const char*) {}
void OrbisHelperThreadAdd(pthread_t) {}
void OrbisHelperThreadRemove(pthread_t) {}
u64 GetAvailablePhysicalMemory() { return 0; }
std::string_view Host::TranslateToStringView(std::string_view, std::string_view msg) { return msg; }
void Host::AddIconOSDMessage(std::string, const char*, std::string_view, float) {}
void Host::ReportErrorAsync(std::string_view, std::string_view) { std::abort(); }

namespace
{
int failures = 0;
void Check(bool passed, const char* message)
{
	if (!passed)
	{
		std::fprintf(stderr, "  FAIL: %s\n", message);
		++failures;
	}
}

void CheckDiscChange(const char* first, const char* second, const char* missing)
{
	// The normal VM open also installs a physical tray callback and optionally
	// starts a block dump. Neither exists in this host test.
	const auto open = [](Error* error) {
		if (!CDVD->open(CDVDsys_GetFile(CDVDsys_GetSourceType()), error))
			return false;
		DoCDVDdetectDiskType();
		return true;
	};
	const auto serial = []() -> std::string {
		IsoReader reader;
		std::vector<u8> data;
		if (!reader.Open() || !reader.ReadFile("SYSTEM.CNF", &data))
			return {};
		return DiscIdentity::PS2Serial({reinterpret_cast<const char*>(data.data()), data.size()});
	};
	const auto mount = [&](const char* image) {
		Error error, restore;
		return CDVDChange::Mount(CDVD_SourceType::Iso, image, error, restore, open);
	};
	using CDVDChange::Result;
	CDVDsys_ChangeSource(CDVD_SourceType::NoDisc);
	Check(mount(first) == Result::Mounted && DoCDVDdetectDiskType() == CDVD_TYPE_PS2CD &&
		serial() == "SLUS-21389", "first disc and type");
	Check(DoCDVDreadTrack(189, CDVD_MODE_2048) == 0, "start read before swap");
	Check(mount(second) == Result::Mounted && DoCDVDdetectDiskType() == CDVD_TYPE_PS2DVD &&
		serial() == "SLUS-21417", "swap cancels pending read and refreshes disc identity");
	s32 dual = -1;
	u32 start = 0;
	Check(CDVD->getDualInfo(&dual, &start) == 0 && dual == 1 && start == 96, "second disc layer break");
	Check(mount(missing) == Result::Restored && CDVDsys_GetFile(CDVDsys_GetSourceType()) == second &&
		serial() == "SLUS-21417", "failed swap reopens the previous disc");
	Check(mount(first) == Result::Mounted && serial() == "SLUS-21389" &&
		CDVD->getDualInfo(&dual, &start) == 0 && !dual, "returning to the CD clears DVD layer metadata");
	// Simulate losing the old mount without deleting either generated image.
	CDVDsys_SetFile(CDVD_SourceType::Iso, std::string(missing) + ".unmounted");
	Check(mount(missing) == Result::Empty && CDVDsys_GetSourceType() == CDVD_SourceType::NoDisc &&
		DoCDVDdetectDiskType() == CDVD_TYPE_NODISC && CDVDsys_GetFile(CDVDsys_GetSourceType()).empty(),
		"both images unavailable leaves an empty tray");
	Check(mount(second) == Result::Mounted && serial() == "SLUS-21417", "disc can be reinserted after recovery");
	DoCDVDclose();
}

void CheckDisc(const char* path, const char* expected_path, unsigned stride, unsigned payload, unsigned prefix,
	unsigned layer, bool damaged)
{
	std::ifstream stream(expected_path, std::ios::binary);
	assert(stream);
	const std::vector<u8> bytes(std::istreambuf_iterator<char>(stream), {});
	const u32 count = (bytes.size() - prefix) / stride;
	assert(count > 128);
	Check(fe::IsDiscImageName(path) && fe::ReadSerial(path) == "SCES-54206", "scanner read BOOT2");
	Error error;
	if (!CDVDapi_Iso.open(path, &error))
	{
		std::fprintf(stderr, "  open: %s\n", error.GetDescription().c_str());
		Check(false, "image opened");
		return;
	}
	Check(CDVDapi_Iso.getDiskType() == (layer ? CDVD_TYPE_PS2DVD : CDVD_TYPE_PS2CD), "image reader disc type");
	Check(DoCDVDdetectDiskType() == (layer ? CDVD_TYPE_PS2DVD : CDVD_TYPE_PS2CD), "guest-visible disc type");
	cdvdTD leadout{};
	Check(CDVDapi_Iso.getTD(0, &leadout) == 0 && leadout.lsn == count, "lead-out excludes image prefix");
	s32 dual = -1;
	u32 start = 0;
	Check(CDVDapi_Iso.getDualInfo(&dual, &start) == 0 && dual == (layer ? 1 : 0) && start == (layer ? layer : count),
		"single or dual-layer volume geometry");
	IsoReader reader;
	std::vector<u8> cnf;
	const bool read = reader.Open(&error) && reader.ReadFile("SYSTEM.CNF", &cnf, &error);
	Check(read && DiscIdentity::PS2Serial({reinterpret_cast<const char*>(cnf.data()), cnf.size()}) == "SCES-54206",
		"VM's ISO9660 path read the same game as the scanner");
	if (!read)
	{
		CDVDapi_Iso.close();
		return;
	}
	std::vector<u8> hash_input;
	std::string name;
	ElfObject elf;
	u32 crc = 0;
	for (u32 offset = 0; offset + 4 <= 20017; offset += 4)
	{
		u32 word;
		std::memcpy(&word, bytes.data() + prefix + (55 + offset / 2048) * stride + payload + offset % 2048, 4);
		crc ^= word;
	}
	Check(fe::ReadAchievementExecutable(path, name, hash_input) && name == "SCES_542.06" &&
		elf.OpenIsoFile(name, reader, false, &error) && elf.GetSize() == 20017 && elf.GetData() == hash_input,
		"game executable bytes agree across sector and cache boundaries");
	Check(elf.HasProgramHeaders() && elf.GetEntryPoint() == 0x100000 && elf.GetCRC() == crc && crc != 0,
		"MIPS ELF entry and patch-selection CRC match the source");
	std::array<u8, 2048> data{}, pending{};
	if (damaged)
	{
		pending.fill(0x59);
		Check(CDVDapi_Iso.readSector(data.data(), count - 1, CDVD_MODE_2048) < 0, "short last frame rejected");
		for (int attempt = 0; attempt < 2; ++attempt)
		{
			CDVDapi_Iso.readTrack(count - 1, CDVD_MODE_2048);
			Check(CDVDapi_Iso.getBuffer(pending.data()) < 0 &&
				std::all_of(pending.begin(), pending.end(), [](u8 v) { return v == 0x59; }), "no stale bytes on retry");
		}
		CDVDapi_Iso.close();
		return;
	}
	Check(CDVDapi_Iso.readTrack(count - 1, CDVD_MODE_2048) == 0 &&
		CDVDapi_Iso.readSector(data.data(), 16, CDVD_MODE_2048) == 0 &&
		CDVDapi_Iso.getBuffer(pending.data()) == 0 &&
		!std::memcmp(pending.data(), bytes.data() + prefix + (count - 1) * stride + payload, 2048),
		"filesystem probe preserves pending drive data");
	Check(CDVDapi_Iso.readSector(data.data(), count, CDVD_MODE_2048) < 0 &&
		CDVDapi_Iso.readTrack(count, CDVD_MODE_2048) == 0 &&
		CDVDapi_Iso.getBuffer(data.data()) == 0, "out-of-range asynchronous compatibility behavior");
	// Alternate distant requests across both read-ahead buffers, superseding
	// the first while the decompressor may already be writing its result.
	for (u32 i = 0; i < 64; ++i)
	{
		const u32 target = (i * 73 + 111) % count;
		Check(DoCDVDreadTrack((target + count / 2) % count, CDVD_MODE_2048) == 0 &&
			DoCDVDreadTrack(target, CDVD_MODE_2048) == 0 && DoCDVDgetBuffer(data.data()) == 0 &&
			!std::memcmp(data.data(), bytes.data() + prefix + target * stride + payload, 2048), "superseded seek");
	}
	struct Request { int mode; unsigned length; };
	const Request modes[] = {{CDVD_MODE_2048, 2048}, {CDVD_MODE_2328, 2328}, {CDVD_MODE_2340, 2340},
		{CDVD_MODE_2352, 2352}, {CDVD_MODE_2368, 2368}, {CDVD_MODE_2448, 2448}};
	for (u32 sector : {0u, 16u, 19u, 55u, 56u, 63u, 64u, 111u, 112u, count - 1, 21u, 21u})
	{
		const u8* reference = bytes.data() + prefix + sector * stride;
		for (const auto [mode, length] : modes)
		{
			std::array<u8, 2464> direct, async;
			direct.fill(0xa5);
			async.fill(0x5a);
			Check(DoCDVDreadSector(direct.data(), sector, mode) == 0, "direct sector read");
			Check(DoCDVDreadTrack(sector, mode) == 0 && DoCDVDgetBuffer(async.data()) == 0,
				"asynchronous sector read");
			Check(std::equal(direct.begin(), direct.begin() + length, async.begin()), "identical transfer bytes and padding");
			Check(std::all_of(direct.begin() + length, direct.end(), [](u8 v) { return v == 0xa5; }) &&
				std::all_of(async.begin() + length, async.end(), [](u8 v) { return v == 0x5a; }), "transfer bounds");
			if (mode == CDVD_MODE_2048)
				Check(!std::memcmp(direct.data(), reference + payload, 2048), "logical payload byte alignment");
			if (stride >= 2352 && (mode == CDVD_MODE_2352 || mode == CDVD_MODE_2448))
				Check(!std::memcmp(direct.data(), reference, std::min(length, stride)), "raw channel bytes preserved");
			if (stride == 2048 && !layer && mode == CDVD_MODE_2352 && std::string_view(path).ends_with(".chd"))
				Check(direct[15] == 1 && !std::memcmp(direct.data() + 16, reference, 2048),
					"raw reconstruction respects CHD MODE1/2048 metadata");
		}
	}
	CDVDapi_Iso.close();
}
} // namespace

int main(int argc, char** argv)
{
	if (argc == 5 && std::string_view(argv[1]) == "--swap")
	{
		CheckDiscChange(argv[2], argv[3], argv[4]);
		std::printf("Disc swap, rollback and reinsertion: %s\n", failures ? "FAIL" : "PASS");
		return failures ? 1 : 0;
	}
	if (argc != 8)
		return 2;
	CDVD = &CDVDapi_Iso;
	CheckDisc(argv[1], argv[2], std::stoul(argv[3]), std::stoul(argv[4]), std::stoul(argv[5]),
		std::stoul(argv[6]), std::stoul(argv[7]) != 0);
	const char* file = std::strrchr(argv[1], '/');
	std::printf("%s: %s (%d failures)\n", file ? file + 1 : argv[1], failures ? "FAIL" : "PASS", failures);
	return failures ? 1 : 0;
}
