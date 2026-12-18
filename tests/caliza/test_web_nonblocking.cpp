// SPDX-FileCopyrightText: 2026 Caliza contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#ifdef CALIZA_LAB
#include "caliza/core/lab.h"
#endif
#include "fe_games.h"
#include "fe_web.h"

#include "libchdr/chd.h"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace
{
std::atomic<int> g_chd_open_calls{0};
std::atomic<int> g_chd_open_finished{0};
int g_failures = 0;

void Check(bool ok, const char* msg)
{
	if (ok)
		std::cout << "  ok    " << msg << "\n";
	else
	{
		std::cerr << "  FAIL  " << msg << "\n";
		++g_failures;
	}
}

void WriteFile(const std::string& path, const std::string& content)
{
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string HttpRequest(uint16_t port, const std::string& method, const std::string& target, const std::string& body = {},
	const std::string& headers = {})
{
	const int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return {};
	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
	{
		close(fd);
		return {};
	}
	const std::string req =
		method + " " + target + " HTTP/1.1\r\n"
		"Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
		"Content-Type: text/plain\r\n"
		"Content-Length: " + std::to_string(body.size()) + "\r\n"
		+ headers + "Connection: close\r\n\r\n" + body;
	(void)send(fd, req.data(), req.size(), 0);
	std::string resp;
	char buf[4096];
	for (;;)
	{
		const ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n <= 0)
			break;
		resp.append(buf, static_cast<size_t>(n));
	}
	close(fd);
	return resp;
}

std::string HttpGet(uint16_t port, const std::string& target)
{
	return HttpRequest(port, "GET", target);
}
} // namespace

// Slow libchdr stub simulating a slow network/USB first CHD open (350 ms).
extern "C" {
chd_error chd_open(const char*, int, chd_file*, chd_file** chd)
{
	g_chd_open_calls.fetch_add(1, std::memory_order_relaxed);
	std::this_thread::sleep_for(std::chrono::milliseconds(350));
	if (chd)
		*chd = nullptr;
	g_chd_open_finished.fetch_add(1, std::memory_order_relaxed);
	return CHDERR_INVALID_DATA;
}
void chd_close(chd_file*) {}
const chd_header* chd_get_header(chd_file*) { return nullptr; }
chd_error chd_read_header(const char*, chd_header*) { return CHDERR_INVALID_DATA; }
chd_error chd_read(chd_file*, uint32_t, void*) { return CHDERR_INVALID_DATA; }
chd_error chd_get_metadata(chd_file*, uint32_t, uint32_t, void*, uint32_t, uint32_t*, uint32_t*, uint8_t*)
{
	return CHDERR_METADATA_NOT_FOUND;
}
const char* chd_error_string(chd_error) { return "invalid data"; }
}

#ifdef CALIZA_LAB
struct LabBackend final : caliza::Backend
{
	caliza::Snapshot GetSnapshot() override
	{
		caliza::Snapshot snapshot;
		caliza::GameEntry game;
		game.id = "catalog-disc";
		game.serial = "TEST-12345";
		snapshot.games.push_back(game);
		return snapshot;
	}
	caliza::CommandId Post(const caliza::Command& cmd) override
	{
		return cmd.type == caliza::CommandType::LaunchGame && cmd.id == "catalog-disc" ? 42 : 0;
	}
	std::vector<caliza::CommandEvent> PollEvents() override { return {}; }
	caliza::FolderListing BrowseFolder(const std::string&, const std::string&, uint32_t, uint32_t) override { return {}; }
};

void TestLab(uint16_t port, const std::string& probe, const std::string& root)
{
	const std::string key(64, 'a'), run(64, 'b');
	const auto pos = probe.find("\"session\":\"") + 11;
	const std::string session = probe.substr(pos, probe.find('"', pos) - pos);
	const std::string auth = "X-Caliza-Key: " + key + "\r\n";
	const std::string headers = auth + "X-Caliza-Session: " + session + "\r\nX-Caliza-Run: " + run + "\r\n";
	auto& lab = caliza::lab::Instance();
	LabBackend backend;
	lab.Attach(backend);
	const auto post = [&](const std::string& action, const std::string& body) {
		return HttpRequest(port, "POST", "/api/lab/" + action, body, headers).find("202 Accepted") != std::string::npos;
	};
	Check(HttpGet(port, "/api/lab/status").find("403") != std::string::npos, "lab needs a key");
	Check(HttpRequest(port, "GET", "/api/lab/status", "", auth + "Origin: http://127.0.0.1:" +
		std::to_string(port) + "\r\n").find("403") != std::string::npos, "browser access rejected");
	Check(HttpRequest(port, "GET", "/api/lab/games", "", auth).find("409") != std::string::npos, "stale session rejected");
	Check(HttpRequest(port, "GET", "/api/lab/games", "", headers).find("TEST-12345") != std::string::npos, "native catalog");
	Check(!post("launch-card", "catalog-disc"), "missing test card rejects launch");
	Check(!post("launch", "/tmp/unlisted.iso") && post("launch", "catalog-disc") && !post("launch", "catalog-disc"),
		"only one catalog launch");
	Check(!post("exit", "exit-menu") && !post("return", "return-to-library"), "no exit during handoff");
	caliza::CommandEvent event;
	event.command = 42;
	event.status = caliza::CommandStatus::Failed;
	lab.Event(event);
	const std::string cards = root + "/lab/cards", card = cards + "/" + run + ".ps2";
	mkdir(cards.c_str(), 0700);
	WriteFile(card, "short");
	Check(!post("launch-card", "catalog-disc"), "short test card rejects launch");
	truncate(card.c_str(), 8 * 1024 * 2 * 528);
	Check(!lab.Failure().empty() &&
		HttpRequest(port, "POST", "/api/lab/launch-card", "catalog-disc", headers + "X-Caliza-Profile-EE: 1\r\n").find("202 Accepted") != std::string::npos &&
		!lab.Seeded() && !lab.ProfileEE(), "card and EE profile wait for matching handoff");
	unlink(card.c_str());
	rmdir(cards.c_str());
	caliza::ConsoleLaunchRequest launch;
	launch.kind = caliza::ConsoleLaunchRequest::Kind::Game;
	launch.command = 41;
	caliza::lab::Controller other;
	other.Attach(backend);
	other.Launch("catalog-disc", run, false, {}, true);
	other.Detach(launch);
	Check(!other.Owned() && !other.ProfileEE() && !other.Return(run), "unrelated user launch stays private");
	launch.command = 42;
	using Controller = caliza::lab::Controller;
	using Recovery = Controller::Recovery;
	using namespace std::chrono_literals;
	Controller watched;
	watched.Attach(backend);
	Check(!watched.Launch("catalog-disc", run, false, "unknown") &&
		watched.Launch("catalog-disc", run, false, "compat") && !watched.Supervised(), "only known Lab supervision modes");
	watched.Detach(launch);
	const auto t = Controller::Clock::now();
	watched.Heartbeat(run, t + 60s);
	watched.Heartbeat(key, t + 100s);
	Check(watched.Supervised() && watched.Compatibility() && !watched.ProfileEE() &&
		watched.Watch(t + 130s, 1, true, false) == Recovery::None &&
		watched.Watch(t + 181s, 1, true, false) == Recovery::Return, "only matching host renews watchdog");
	Check(watched.Watch(t + 250s, 2, true, false) == Recovery::None &&
		watched.Watch(t + 311s, 2, true, true) == Recovery::None &&
		watched.Watch(t + 372s, 2, false, false) == Recovery::None &&
		watched.Watch(t + 430s, 2, true, false) == Recovery::None &&
		watched.Watch(t + 433s, 2, true, false) == Recovery::Reload &&
		!watched.TakeReturn() && watched.Watch(t + 510s, 2, true, false) == Recovery::None,
		"stalled CPU reload is one-shot and excludes progress, shutdown and card writes");
	Controller returning;
	returning.Attach(backend);
	returning.Launch("catalog-disc", run, false, "gym");
	returning.Detach(launch);
	returning.RequestCheckpoint(run, true, "3");
	Check(returning.Watch(t + 300s, 1, true, false) == Recovery::None, "no recovery during checkpoint");
	caliza::lab::Checkpoint pending;
	returning.TakeCheckpoint(pending);
	returning.FinishCheckpoint("");
	Check(returning.Return(run) && returning.TakeReturn() &&
		returning.Watch(t + 400s, 1, true, false) == Recovery::None, "watchdog leaves orderly shutdown alone");
	lab.Detach(launch);
	Check(lab.Watch(t + 500s, 1, true, false) == Recovery::None && !lab.Supervised(), "ordinary launch has no watchdog");
	Check(lab.Owned() && lab.Seeded() && !lab.Return(key), "return scoped to run");
	Check(!post("pad", "1 128 128 128 128 100") && !post("pad", "8 256 128 128 128 150") &&
		!post("pad", "8 128 128 128 128 99999") && post("pad", "8 128 0 128 128 100"), "bounded input only");
	caliza::lab::Pad pad;
	Check(lab.ReadPad(pad) && pad.buttons == 8 && pad.ly == 0, "input reaches pad");
	std::this_thread::sleep_for(std::chrono::milliseconds(110));
	Check(!lab.ReadPad(pad), "input expires without client");
	const auto get = [&](const std::string& action) {
		return HttpRequest(port, "GET", "/api/lab/" + action, "", headers);
	};
	Check(lab.ProfileEE() && get("status").find("\"profile_ee_requested\":true") != std::string::npos,
		"EE profiling request acknowledged for the owned launch");
	Check(get("logs?source=../lab/key&offset=0").find("409") != std::string::npos &&
		get("logs?source=boot&offset=-1").find("409") != std::string::npos, "logs restricted to known sources and byte offsets");
	WriteFile(root + "/boot.log", std::string(32768, 'a') + "END");
	const auto chunk = get("logs?source=boot&offset=0");
	Check(chunk.find("0 32771\n") != std::string::npos && chunk.find("END") == std::string::npos &&
		get("logs?source=boot&offset=32768").find("32768 32771\nEND") != std::string::npos, "bounded incremental log reads");
	WriteFile(root + "/boot.log", "ABC");
	Check(get("logs?source=boot&offset=32771").find("0 3\nABC") != std::string::npos, "log truncation resets cursor");
	unlink((root + "/boot.log").c_str());
	caliza::lab::Checkpoint job;
	Check(!post("save", "1") && !post("load", "10") && !post("load", "../") &&
		!lab.RequestCheckpoint(key, true, "2"), "only private slots on the same launch");
	Check(post("save", "2") && !post("return", "return-to-library") && !post("frame", "") &&
		!post("load", "2") && !post("pad", "8 128 128 128 128 100") &&
		lab.TakeCheckpoint(job) && job.id == 1 && job.slot == 2 && job.save && !lab.TakeCheckpoint(job) &&
		get("checkpoint").find("\"pending\":true") != std::string::npos, "checkpoint serialized until CPU completion");
	lab.FinishCheckpoint("busy card");
	Check(get("checkpoint").find("busy card") != std::string::npos && post("load", "3") &&
		lab.TakeCheckpoint(job) && !job.save && job.slot == 3 && job.id == 2, "checkpoint reports failures and can retry");
	lab.FinishCheckpoint("");
	Check(get("checkpoint").find("\"pending\":false,\"error\":\"\"") != std::string::npos, "load completed");
	Check(post("frame", "") && lab.TakeRequest() && !post("frame", "") && !post("load", "2"), "one outstanding readback");
	lab.PublishFrame(1, 1, {0xff332211});
	Check(HttpRequest(port, "GET", "/api/lab/frame", "", headers).find("P6\n1 1\n255\n\x11\x22\x33") !=
		std::string::npos, "GS sample serialized");
	std::vector<uint32_t> rgba(640 * 480);
	std::string expected = "P6\n640 480\n255\n";
	for (size_t i = 0; i < rgba.size(); ++i)
	{
		rgba[i] = static_cast<uint32_t>(i) * 0x02030405u;
		expected.append(reinterpret_cast<const char*>(&rgba[i]), 3);
	}
	std::string image;
	Check(!lab.TakeRequest() && lab.RequestFrame(run) && lab.TakeRequest() && !lab.TakeRequest() &&
		!lab.ReadFrame(run, image), "frame request is single-use, no premature read");
	lab.PublishFrame(640, 480, std::move(rgba));
	Check(!lab.ReadFrame(key, image) && lab.ReadFrame(run, image) && image == expected,
		"full-size capture matches RGB reference including zeros and alpha removal");
	Check(lab.ReadFrame(run, image) && image.empty(), "second read cannot repeat the previous image");
	Check(lab.RequestFrame(run) && lab.TakeRequest(), "new request after capture");
	lab.PublishFrame(640, 480, {1});
	Check(lab.ReadFrame(run, image) && image.empty(), "invalid readback cannot leak old pixels");
	Check(post("return", "return-to-library") && lab.TakeReturn() && !lab.TakeReturn() && !post("return", "return-to-library"),
		"exactly one return request");
}
#endif

int main()
{
	char tmpl[] = "/tmp/caliza-web-nonblock-XXXXXX";
	char* dir = mkdtemp(tmpl);
	Check(dir != nullptr, "created temp dir");
	if (!dir)
		return 1;
	const std::string root(dir);
	const std::string games = root + "/games";
	const std::string settings = root + "/settings";
	const std::string covers = root + "/covers";
	const std::string cache = root + "/cache";
	(void)mkdir(games.c_str(), 0755);
	(void)mkdir(settings.c_str(), 0755);
	(void)mkdir(covers.c_str(), 0755);
	(void)mkdir(cache.c_str(), 0755);

	WriteFile(root + "/gs.ini", "Caliza/Renderer=paraLLEl\n");
	const std::string chd = games + "/Slow Share Game (USA).chd";
	WriteFile(chd, "MComprHD");
	fe::SetSerialCacheFile(cache + "/chd-serials.txt");
	fe::SetGameDbFile("bin/resources/GameIndex.yaml");
	const std::string disc = games + "/Episode.chd";
	WriteFile(disc, "MComprHD");
	struct stat st{};
	stat(disc.c_str(), &st);
	WriteFile(cache + "/chd-serials.txt", disc + "\t8\t" + std::to_string(st.st_mtime) + "\tSLUS-21389\n");

	fe::WebConfig cfg;
	cfg.game_dirs = {games};
#ifdef CALIZA_LAB
	cfg.top_dir = root;
	mkdir((root + "/lab").c_str(), 0700);

#endif
	cfg.settings_dir = settings;
	cfg.gs_ini = root + "/gs.ini";
	cfg.covers_dir = covers;
	cfg.cache_dir = cache;
	cfg.port = 18844;
	std::atomic<uint32_t> active_crc{0};
	cfg.probe_frames = [] { return 100u; };
	cfg.probe_shelf_frames = [] { return 24u; };
	std::atomic<bool> running{false};
	cfg.probe_running = [&] { return running.load(); };
	cfg.probe_elf_crc = [&] { return active_crc.load(); };

	fe::WebServer server;
	Check(server.Start(cfg), "WebServer started on loopback");
	if (server.Port() == 0)
		return 1;

	const std::string menu_probe = HttpGet(server.Port(), "/api/probe");
	Check(menu_probe.find("\"shelf_frames\":24") != std::string::npos &&
		menu_probe.find("\"elf_crc\":\"00000000\"") != std::string::npos, "menu probe reports presentation progress without an ELF");
#ifdef CALIZA_LAB
	const auto at = menu_probe.find("\"session\":\"") + 11;
	const std::string session = menu_probe.substr(at, menu_probe.find('"', at) - at);
	const std::string auth = "X-Caliza-Key: " + std::string(64, 'a') + "\r\nX-Caliza-Session: " + session + "\r\n";
	auto request = [&](const std::string& headers) {
		return HttpRequest(server.Port(), "POST", "/api/control/pair", "012345", headers);
	};
	Check(request(auth + "Origin: http://127.0.0.1:" + std::to_string(server.Port()) + "\r\n").find("403") != std::string::npos,
		"browser cannot initiate pairing");
	Check(request(auth).find("202 Accepted") != std::string::npos, "computer waits for local approval");
	const auto pending = server.ComputerStatus();
	Check(pending.find("012345/") == 0 && !server.ConfirmComputer("012345/0"), "code is bound to the exact request");
	Check(HttpRequest(server.Port(), "GET", "/api/control/status", "", auth).find("403") != std::string::npos,
		"pending requests have no control");
	Check(request(std::string(auth).replace(14, 64, std::string(64, 'b'))).find("409") != std::string::npos,
		"second computer cannot take over a request");
	Check(server.ConfirmComputer(pending) && request(auth).find("\"paired\":true") != std::string::npos,
		"approved computer connects without a restart");
	Check(HttpRequest(server.Port(), "GET", "/api/control/status", "", auth).find("200 OK") != std::string::npos,
		"paired computer can query status");
	Check(server.ConfirmComputer("connected") && !server.ConfirmComputer(pending), "disconnect and reject replay");
	Check(request(auth).find("202 Accepted") != std::string::npos && !server.ConfirmComputer(pending) &&
		server.ConfirmComputer(server.ComputerStatus()), "second approval uses a new request ID");
	running = true;
	TestLab(server.Port(), menu_probe, root);
	unlink((root + "/lab/key").c_str());
	rmdir((root + "/lab").c_str());
#else
	running = true;
	Check(HttpGet(server.Port(), "/api/lab/status").find("404") != std::string::npos, "no lab API on regular builds");
#endif
	server.SetNowPlaying(chd);
	const std::string bios_probe = HttpGet(server.Port(), "/api/probe");
	Check(bios_probe.find("\"elf_crc\":\"00000000\"") != std::string::npos, "BIOS vsyncs are not credited to a game");
	active_crc = 0x44a8a22a;

	const auto t0 = std::chrono::steady_clock::now();
	const std::string resp = HttpGet(server.Port(), "/api/games");
	const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - t0).count();

	Check(resp.find("200 OK") != std::string::npos, "GET /api/games returned HTTP 200");
	Check(resp.find("Slow Share Game") != std::string::npos, "GET /api/games immediately returned filename title");
	Check(elapsed_ms < 150, ("GET /api/games did not block on 350ms CHD open (" + std::to_string(elapsed_ms) + " ms)").c_str());

	// Wait for the background serial worker to finish resolving the slow CHD off the request thread.
	for (int i = 0; i < 40 && g_chd_open_finished.load() == 0; ++i)
		std::this_thread::sleep_for(std::chrono::milliseconds(25));
	Check(g_chd_open_calls.load() == 1 && g_chd_open_finished.load() == 1,
		"background serial worker resolved the uncached CHD off the request thread");
	const std::string game_probe = HttpGet(server.Port(), "/api/probe");
	Check(game_probe.find("\"elf_crc\":\"44A8A22A\"") != std::string::npos &&
		game_probe.find("\"game_sequence\":1") != std::string::npos,
		"game probe identifies the active ELF and catalog lookups do not change the launch sequence");
	server.SetNowPlaying("");

	const std::string settings_resp = HttpGet(server.Port(), "/api/settings?id=%40global");
	Check(settings_resp.find("\"renderer\":\"parallel-gs\"") != std::string::npos,
		"GET /api/settings exposes the effective paraLLEl-GS renderer");
	Check(settings_resp.find("\"schema_version\":2") != std::string::npos,
		"GET /api/settings exposes live schema metadata");
	Check(settings_resp.find("\"filter\"") != std::string::npos,
		"schema metadata remains available for renderer filtering");
	const std::string x2_resp = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global", "set upscale_multiplier=2\n");
	Check(x2_resp.find("200 OK") != std::string::npos, "POST logical PGS X2 resolution accepted");
	{
		std::ifstream in(root + "/gs.ini", std::ios::binary);
		const std::string ini((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		Check(ini.find("upscale_multiplier=1\n") != std::string::npos && ini.find("pgsSuperSampling=1\n") != std::string::npos,
			"logical PGS X2 wrote upscale_multiplier + pgsSuperSampling as one backend mutation");
	}
	const std::string x4_resp = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global", "set upscale_multiplier=3\n");
	Check(x4_resp.find("200 OK") != std::string::npos, "POST logical PGS 2x(X4) resolution accepted");
	{
		std::ifstream in(root + "/gs.ini", std::ios::binary);
		const std::string ini((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		Check(ini.find("upscale_multiplier=2\n") != std::string::npos && ini.find("pgsSuperSampling=0\n") != std::string::npos,
			"logical PGS 2x(X4) wrote upscale_multiplier=2 and reset explicit super sampling");
	}
	const std::string reset_resp = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global", "unset upscale_multiplier\n");
	Check(reset_resp.find("200 OK") != std::string::npos, "POST PGS resolution reset accepted");
	{
		std::ifstream in(root + "/gs.ini", std::ios::binary);
		const std::string ini((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		Check(ini.find("upscale_multiplier=") == std::string::npos && ini.find("pgsSuperSampling=") == std::string::npos,
			"PGS resolution reset cleared the composite state");
	}
	const std::string invalid_resp = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global", "set upscale_multiplier=4\n");
	Check(invalid_resp.find("400") != std::string::npos, "web API rejects newly selected unsafe resolution values");
	const std::string hidden_fg = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global", "set Caliza/FrameGeneration=true\n");
	Check(hidden_fg.find("400") != std::string::npos, "web API rejects hidden/unvalidated FrameGeneration");
	const std::string hidden_pgs = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global", "set pgsSuperSampling=5\n");
	Check(hidden_pgs.find("400") != std::string::npos, "web API rejects direct pgsSuperSampling mutation");
	const std::string hw_only_on_pgs = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global", "set fxaa=true\n");
	Check(hw_only_on_pgs.find("400") != std::string::npos, "web API rejects Vulkan-only fxaa when paraLLEl-GS is active");
	const std::string switch_and_set = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global",
		"set Caliza/Renderer=Software\nset upscale_multiplier=2\n");
	Check(switch_and_set.find("400") != std::string::npos,
		"web API tracks renderer change within the same POST batch and rejects 2x on Software");


	// Numeric EmuCore/GS/Renderer remains a boot-compatible renderer selector: 18 is paraLLEl-GS.
	WriteFile(root + "/gs.ini", "EmuCore/GS/Renderer=18\n");
	const std::string numeric_pgs = HttpGet(server.Port(), "/api/settings?id=%40global");
	Check(numeric_pgs.find("\"renderer\":\"parallel-gs\"") != std::string::npos,
		"web projection honors numeric EmuCore/GS/Renderer=18 as paraLLEl-GS");
	const std::string numeric_x2 = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global", "set upscale_multiplier=2\n");
	Check(numeric_x2.find("200 OK") != std::string::npos, "numeric PGS logical X2 resolution accepted");
	{
		std::ifstream in(root + "/gs.ini", std::ios::binary);
		const std::string ini((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		Check(ini.find("EmuCore/GS/Renderer=18\n") != std::string::npos,
			"numeric PGS ini key remains intact through web mutation");
		Check(ini.find("upscale_multiplier=1\n") != std::string::npos && ini.find("pgsSuperSampling=1\n") != std::string::npos,
			"numeric PGS resolution mutation wrote the composite key pair");
	}

	// Numeric 13 is software, with resolution fixed at native 1x.
	WriteFile(root + "/gs.ini", "EmuCore/GS/Renderer=13\n");
	const std::string numeric_sw = HttpGet(server.Port(), "/api/settings?id=%40global");
	Check(numeric_sw.find("\"renderer\":\"software\"") != std::string::npos,
		"web projection honors numeric EmuCore/GS/Renderer=13 as software");
	const std::string numeric_sw_rejected = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global", "set upscale_multiplier=2\n");
	Check(numeric_sw_rejected.find("400") != std::string::npos, "numeric software renderer rejects non-native resolution");

	// A non-empty Caliza/Renderer keeps precedence over either numeric compatibility value.
	WriteFile(root + "/gs.ini", "Caliza/Renderer=Hardware\nEmuCore/GS/Renderer=18\n");
	Check(HttpGet(server.Port(), "/api/settings?id=%40global").find("\"renderer\":\"vulkan\"") != std::string::npos,
		"Caliza Hardware suppresses numeric PGS fallback");
	const std::string endpoint = "/api/settings?id=Episode.chd";
	const std::string profile = settings + "/SLUS-21389.ini";
	const auto automatic = HttpGet(server.Port(), endpoint);
	Check(automatic.find("\"gamefixes\":{") != std::string::npos &&
		automatic.find("\"UserHacks_HalfPixelOffset\":\"4\"") != std::string::npos &&
		automatic.find("UserHacks_TargetPageRearranging") == std::string::npos,
		"the panel only receives editable hardware defaults, not internal page controls");
	Check(HttpRequest(server.Port(), "POST", "/api/settings?id=%40global", "set UserHacks=true\n").rfind("HTTP/1.1 400 ", 0) == 0,
		"manual hardware overrides cannot leak into the global layer");
	Check(HttpRequest(server.Port(), "POST", endpoint, "set UserHacks_HalfPixelOffset=2\nset UserHacks_TargetPageRearranging=false\n")
		.rfind("HTTP/1.1 400 ", 0) == 0 && access(profile.c_str(), F_OK) != 0,
		"reject direct internal writes without committing an earlier valid override");
	WriteFile(profile, "UserHacks_AutoFlushLevel=2\nUserHacks=false\n");
	Check(HttpRequest(server.Port(), "POST", endpoint, "set UserHacks_HalfPixelOffset=2\n").find("200 OK") != std::string::npos,
		"changing one hardware fix succeeds");
	{
		std::ifstream in(profile);
		const std::string ini(std::istreambuf_iterator<char>(in), {});
		Check(ini.find("UserHacks=true\n") != std::string::npos &&
			ini.find("UserHacks_TargetPageRearranging=true\n") != std::string::npos &&
			ini.find("UserHacks_TextureInsideRt=1\n") != std::string::npos &&
			ini.find("UserHacks_HalfPixelOffset=2\n") != std::string::npos &&
			ini.find("UserHacks_AutoFlushLevel=2\n") != std::string::npos,
			"Xenosaga III keeps its transition and texture fixes plus the player's existing override");
	}
	WriteFile(root + "/gs.ini", "Caliza/Renderer=paraLLEl\nEmuCore/GS/Renderer=13\n");
	Check(HttpGet(server.Port(), "/api/settings?id=%40global").find("\"renderer\":\"parallel-gs\"") != std::string::npos,
		"Caliza paraLLEl suppresses numeric software fallback");

	// Regression: batched commands are sequential. Once the renderer line in the same batch has
	// switched to PGS, the following logical X2 resolution must use PGS composite translation.
	WriteFile(root + "/gs.ini", "Caliza/Renderer=Hardware\nupscale_multiplier=3\n");
	const std::string batch_resp = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global",
		"set Caliza/Renderer=paraLLEl\nset upscale_multiplier=2\n");
	Check(batch_resp.find("200 OK") != std::string::npos, "renderer+resolution batch accepted");
	{
		std::ifstream in(root + "/gs.ini", std::ios::binary);
		const std::string ini((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		Check(ini.find("Caliza/Renderer=paraLLEl\n") != std::string::npos,
			"batched renderer update was written");
		Check(ini.find("upscale_multiplier=1\n") != std::string::npos && ini.find("pgsSuperSampling=1\n") != std::string::npos,
			"batched resolution used post-renderer PGS state rather than stale pre-batch hardware state");
	}


	// In a global batch, unsetting Caliza/Renderer must also expose the numeric fallback for the
	// next command; the pre-batch global snapshot is not a second stale copy of the file being edited.
	WriteFile(root + "/gs.ini", "Caliza/Renderer=Hardware\nEmuCore/GS/Renderer=18\nupscale_multiplier=3\n");
	const std::string unset_batch_resp = HttpRequest(server.Port(), "POST", "/api/settings?id=%40global",
		"unset Caliza/Renderer\nset upscale_multiplier=2\n");
	Check(unset_batch_resp.find("200 OK") != std::string::npos, "global unset-renderer+resolution batch accepted");
	{
		std::ifstream in(root + "/gs.ini", std::ios::binary);
		const std::string ini((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		Check(ini.find("upscale_multiplier=1\n") != std::string::npos && ini.find("pgsSuperSampling=1\n") != std::string::npos,
			"global batch used numeric PGS fallback after unsetting Caliza renderer");
	}

	server.Stop();
	(void)unlink(profile.c_str());
	(void)unlink(disc.c_str());
	(void)unlink(chd.c_str());
	(void)unlink((cache + "/chd-serials.txt").c_str());
	(void)rmdir(cache.c_str());
	(void)rmdir(covers.c_str());
	(void)rmdir(settings.c_str());
	(void)rmdir(games.c_str());
	(void)rmdir(root.c_str());

	if (g_failures != 0)
	{
		std::cerr << "test_web_nonblocking: " << g_failures << " failure(s)\n";
		return 1;
	}
	std::cout << "test_web_nonblocking: PASS\n";
	return 0;
}
