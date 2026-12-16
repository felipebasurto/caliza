// SPDX-License-Identifier: GPL-3.0-or-later
// Private shadPS4 guest. Use a disposable /data mount, no physical console services.
#include "Config.h"
#include "shad-pgs/guest.h"
#include "VMManager.h"
#include "Memory.h"
#include "Host.h"
#include "common/Error.h"
#include "common/MemorySettingsInterface.h"
#include "ps4/include/CalizaPadInput.h"
#include <orbis/SystemService.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>
#include <cstdio>
#include <vector>

extern "C" void orbis_ps4_load_system_modules();
extern "C" uint32_t ps4_probe_elf_crc();
extern "C" uint64_t ps4_probe_frames();
extern bool g_orbis_sw_on_gl;

namespace
{
MemorySettingsInterface base, game, input, secrets;
unsigned limit, stride, video, format;
struct Press
{
	unsigned first, last, mask;
};
Press presses[256];
unsigned npress;

bool read_plan()
{
	FILE* f = std::fopen("/data/caliza/run.txt", "r");
	if (!f)
		return false;
	bool ok = std::fscanf(f, "%u%u%u%u%u", &limit, &stride, &video, &format, &npress) == 5 &&
		limit && limit <= 30000 && stride && limit / stride <= 300 && video <= 1 && format <= 2 && npress <= 256;
	for (unsigned i = 0; ok && i < npress; ++i)
	{
		auto& p = presses[i];
		ok = std::fscanf(f, "%u%u%u", &p.first, &p.last, &p.mask) == 3 && p.first && p.first <= p.last && p.last <= limit;
	}
	unsigned bridge = 0;
	if (ok && std::fscanf(f, "%u", &bridge) == 1)
		ShadPGS::active = bridge == 1;
	std::fclose(f);
	return ok && bridge <= 1;
}

// Linear VideoOut buffers let shadPS4 show the same CPU pixels as the captures.
// Drop a window update if the previous flip is pending. Never block the GS.
constexpr int width = 640, height = 480;
void* buffers[2];
int handle = -1;
unsigned submitted, shown;

bool open_video()
{
	constexpr size_t bytes = width * height * 4;
	constexpr size_t alignment = 0x4000;
	off_t phys;
	handle = sceVideoOutOpen(0xff, 0, 0, nullptr);
	if (handle < 0 || sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), bytes * 2, alignment, 0, &phys) ||
		sceKernelMapDirectMemory(&buffers[0], bytes * 2, 0x33, 0, phys, alignment))
		return false;
	buffers[1] = static_cast<unsigned char*>(buffers[0]) + bytes;
	OrbisVideoOutBufferAttribute attr{};
	sceVideoOutSetBufferAttribute(&attr, ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB,
		ORBIS_VIDEO_OUT_TILING_MODE_LINEAR, 0, width, height, width);
	return sceVideoOutRegisterBuffers(handle, 0, buffers, 2, &attr) >= 0;
}

void display(const unsigned char* pixels, int w, int h, int pitch)
{
	OrbisVideoOutFlipStatus status{};
	if (submitted)
	{
		if (sceVideoOutGetFlipStatus(handle, &status) < 0 || status.flipArg != submitted)
			return;
		shown = submitted;
	}
	// Source dimensions normally stay fixed for hundreds of frames.
	static unsigned columns[width];
	static int last_width;
	if (last_width != w)
	{
		for (int x = 0; x < width; ++x)
			columns[x] = x * w / width;
		last_width = w;
	}
	const unsigned index = submitted % 2;
	auto* out = static_cast<uint32_t*>(buffers[index]);
	for (int y = 0; y < height; ++y)
	{
		const auto* row = reinterpret_cast<const uint32_t*>(pixels + (y * h / height) * pitch);
		for (int x = 0; x < width; ++x)
			*out++ = row[columns[x]] | 0xff000000u;
	}
	if (sceVideoOutSubmitFlip(handle, index, ORBIS_VIDEO_OUT_FLIP_VSYNC, submitted + 1) >= 0)
		++submitted;
}

bool capture(unsigned frame, const unsigned char* pixels, int w, int h, int pitch)
{
	char name[96];
	std::snprintf(name, sizeof(name), "/data/caliza/frame-%06u.rgba", frame);
	FILE* f = std::fopen(name, "wb");
	if (!f)
		return false;
	int y = 0;
	for (; y < h; ++y)
		if (std::fwrite(pixels + y * pitch, 4, w, f) != static_cast<size_t>(w))
			break;
	return std::fclose(f) == 0 && y == h;
}

void finish(const char* message)
{
	std::printf("[shad-game] %s\n", message);
	std::fflush(stdout);
	sceSystemServiceLoadExec("exit", nullptr);
}
} // namespace

extern "C" void __wrap_orbis_present_frame(const unsigned char* pixels, int w, int h, int pitch)
{
	static unsigned count;
	if (!pixels || w <= 0 || h <= 0 || w > 2048 || h > 2048 || pitch < 4*w || count >= limit)
		return;
	++count;
	orbis_padmap::State state{};
	for (unsigned i = 0; i < npress; ++i)
		if (count >= presses[i].first && count <= presses[i].last)
			state.buttons |= presses[i].mask;
	CalizaPad::ports[0].Publish(orbis_padmap::Apply(orbis_padmap::Config{}, state));
	if (video)
		display(pixels, w, h, pitch);
	if (count % stride && count != limit)
		return;
	if (!capture(count, pixels, w, h, pitch))
		return finish("capture failed");
	std::printf("[shad-game] frame=%u width=%d height=%d crc=%08x vsync=%llu shown=%u pad=%x\n",
		count, w, h, ps4_probe_elf_crc(), static_cast<unsigned long long>(ps4_probe_frames()), shown, state.buttons);
	std::fflush(stdout);
	if (count == limit)
		finish("complete");
}

namespace ShadPGS
{
bool active = false;
static int channel;
static unsigned frames;
static std::vector<uint8_t> batch;
static std::vector<uint8_t> pixels;
extern "C" int sceNetInit();
extern "C" int sceNetSocket(const char*, int, int, int);
extern "C" int sceNetConnect(int, const void*, unsigned);
extern "C" int sceNetSend(int, const void*, size_t, int);
extern "C" int sceNetRecv(int, void*, size_t, int);

static bool connect()
{
	FILE* f = std::fopen("/data/caliza/pgs.bin", "rb");
	if (!f)
		return false;
	uint8_t endpoint[18];
	const bool valid = std::fread(endpoint, 1, sizeof(endpoint), f) == sizeof(endpoint);
	std::fclose(f);
	if (!valid || sceNetInit() < 0)
		return false;
	channel = sceNetSocket("caliza_pgs", 2, 1, 0);
	const uint8_t loopback[16] = {16, 2, endpoint[0], endpoint[1], 127, 0, 0, 1};
	if (channel < 0 || sceNetConnect(channel, loopback, sizeof(loopback)) != 0)
		return false;
	batch.insert(batch.end(), endpoint + 2, endpoint + 18);
	return true;
}

static void flush()
{
	for (size_t pos = 0; pos < batch.size();)
	{
		const int n = sceNetSend(channel, batch.data() + pos, batch.size() - pos, 0);
		if (n <= 0)
			return finish("pgs write failed");
		pos += n;
	}
	batch.clear();
}

static void send(Op op, uint32_t value, const uint8_t* data = nullptr, size_t bytes = 0)
{
	const Request header{op, value};
	const auto* ptr = reinterpret_cast<const uint8_t*>(&header);
	batch.insert(batch.end(), ptr, ptr + sizeof(header));
	if (bytes)
		batch.insert(batch.end(), data, data + bytes);
	if (batch.size() >= 128 * 1024)
		flush();
}

static void receive(void* data, size_t bytes)
{
	flush();
	for (size_t pos = 0; pos < bytes;)
	{
		const int n = sceNetRecv(channel, static_cast<uint8_t*>(data) + pos, bytes - pos, 0);
		if (n <= 0)
			return finish("pgs read failed");
		pos += n;
	}
}

void reset()
{
	send(Op::Reset, 0);
	pixels.clear();
}

void transfer(const uint8_t* mem, uint32_t words)
{
	send(Op::Transfer, words, mem, size_t(words) * 16);
}

void read_fifo(uint8_t* mem, uint32_t words)
{
	send(Op::ReadFIFO, words);
	receive(mem, size_t(words) * 16);
}

void vsync(const void* regs, uint32_t field, bool written)
{
	++frames;
	const bool read = video || frames % stride == 0 || frames == limit;
	send(Op::VSync, (field & Field) | (written ? Written : 0) | (read ? ReadPixels : 0), static_cast<const uint8_t*>(regs), Registers);
	Response result{};
	receive(&result, sizeof(result));
	if (result.width > MaxSide || result.height > MaxSide || result.reuse > 1)
		return finish("pgs invalid dimensions");
	if (read && result.width && result.height)
	{
		const size_t bytes = result.width * result.height * 4;
		if (result.reuse && pixels.size() != bytes)
			return finish("pgs missing prior scanout");
		if (!result.reuse)
		{
			pixels.resize(bytes);
			receive(pixels.data(), bytes);
		}
		__wrap_orbis_present_frame(pixels.data(), result.width, result.height, result.width * 4);
	}
	else
	{
		static const uint8_t black[4] = {};
		__wrap_orbis_present_frame(black, 1, 1, 4);
	}
}
} // namespace ShadPGS

extern "C" int __wrap_main()
{
	orbis_ps4_load_system_modules();
	std::puts("[shad-game] begin");
	std::fflush(stdout);
	EmuFolders::AppRoot = EmuFolders::DataRoot = EmuFolders::Settings = "/data/caliza";
	EmuFolders::Resources = "/app0/resources";
	EmuFolders::Bios = "/data/caliza/bios";
	EmuFolders::Logs = "/data/caliza/logs";
	EmuFolders::MemoryCards = "/data/caliza/memcards";
	EmuFolders::Savestates = "/data/caliza/sstates";
	EmuFolders::Snapshots = "/data/caliza/snaps";
	EmuFolders::GameSettings = "/data/caliza/gamesettings";
	EmuFolders::InputProfiles = "/data/caliza/input";
	EmuFolders::Textures = "/data/caliza/textures";
	EmuFolders::Cache = "/data/caliza/cache";
	EmuFolders::Cheats = "/data/caliza/cheats";
	EmuFolders::Patches = "/data/caliza/patches";
	{
		auto lock = Host::GetSettingsLock();
		Host::Internal::SetBaseSettingsLayer(&base);
		Host::Internal::SetSecretsSettingsLayer(&secrets);
		Host::Internal::SetGameSettingsLayer(&game, lock);
		Host::Internal::SetInputSettingsLayer(&input, lock);
	}
	if (!read_plan() || (video && !open_video()))
	{
		finish("plan or video init failed");
		return 1;
	}
	if (ShadPGS::active && !ShadPGS::connect())
	{
		finish("pgs connection failed");
		return 1;
	}
	const auto renderer = ShadPGS::active ? GSRendererType::Null : GSRendererType::SW;
	std::printf("[shad-game] renderer=%s\n", ShadPGS::active ? "pgs-host" : "sw");
	std::fflush(stdout);
	g_orbis_sw_on_gl = false;
	for (const char* k : {"EnableEE", "EnableIOP", "EnableVU0", "EnableVU1", "EnableFastmem", "EnableEECache"})
		base.SetBoolValue("EmuCore/CPU/Recompiler", k, false);
	base.SetBoolValue("EmuCore/Speedhacks", "vuThread", false);
	base.SetBoolValue("EmuCore/GS", "VsyncEnable", false);
	base.SetIntValue("EmuCore/GS", "Renderer", static_cast<int>(renderer));
	base.SetIntValue("EmuCore/GS", "extrathreads", 0);
	base.SetStringValue("Filenames", "BIOS", "bios.bin");
	base.SetStringValue("Pad1", "Type", "DualShock2");
	base.SetStringValue("SPU2/Output", "OutputModule", "nullout");
	base.SetBoolValue("DEV9/Eth", "EthEnable", false);
	EmuConfig.GS.Renderer = renderer;
	EmuConfig.Speedhacks.vuThread = false;
	VMBootParameters params;
	const char* images[] = {"/data/caliza/disc.chd", "/data/caliza/disc.iso", "/data/caliza/disc.bin"};
	params.filename = images[format];
	params.fast_boot = true;
	base.SetStringValue("EmuCore", "Filename", params.filename.c_str());
	Error error;
	if (!VMManager::Internal::CPUThreadInitialize() || !SysMemory::Reset())
	{
		finish("memory init failed");
		return 1;
	}
	std::puts("[shad-game] initializing VM");
	std::fflush(stdout);
	const auto result = VMManager::Initialize(params, &error);
	std::printf("[shad-game] init=%d %s\n", static_cast<int>(result), error.GetDescription().c_str());
	std::fflush(stdout);
	if (result != VMBootResult::StartupSuccess)
	{
		finish("startup failed");
		return 2;
	}
	std::printf("[shad-game] disc=%s crc=%08x elf=%s\n", VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC(), VMManager::GetDiscELF().c_str());
	std::fflush(stdout);
	VMManager::SetState(VMState::Running);
	while (VMManager::GetState() == VMState::Running)
		VMManager::Execute();
	sceSystemServiceLoadExec("exit", nullptr);
	return 0;
}
