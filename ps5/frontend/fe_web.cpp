// PS5 port frontend: the settings page's web server (see fe_web.h).
//
// Copyright (C) 2026 swordpdf
// SPDX-License-Identifier: GPL-3.0-or-later

#ifdef CALIZA_LAB
#include "caliza/core/lab.h"
#include <charconv>
#endif
#include "fe_web.h"
#include "fe_modern_controls.h"
#include "fe_settings.h"
#include "fe_i18n.h"
#include "caliza/core/settings_schema.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef ORBIS_PS4
void OrbisHelperThreadAdd(pthread_t thread);
void OrbisHelperThreadRemove(pthread_t thread);
extern "C" int scePthreadSetprio(pthread_t thread, int prio);
#endif

namespace fe
{
// The settings files, memory cards, patch groups and recommended settings (vk-285-114: fe_settings.cpp, shared with the
// shelf's options sheet).
using namespace settings;

namespace
{
double Now()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int HexValue(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

std::string UrlDecode(const std::string& s)
{
	std::string out;
	for (size_t i = 0; i < s.size(); i++)
	{
		if (s[i] == '+')
			out += ' ';
		else if (s[i] == '%' && i + 2 < s.size() && HexValue(s[i + 1]) >= 0 && HexValue(s[i + 2]) >= 0)
		{
			out += static_cast<char>(HexValue(s[i + 1]) * 16 + HexValue(s[i + 2]));
			i += 2;
		}
		else
			out += s[i];
	}
	return out;
}

std::string QueryValue(const std::string& query, const char* name)
{
	const std::string want = name;
	size_t pos = 0;
	while (pos <= query.size())
	{
		size_t amp = query.find('&', pos);
		if (amp == std::string::npos)
			amp = query.size();
		const std::string part = query.substr(pos, amp - pos);
		const size_t eq = part.find('=');
		if (UrlDecode(part.substr(0, eq)) == want)
			return eq == std::string::npos ? std::string() : UrlDecode(part.substr(eq + 1));
		pos = amp + 1;
	}
	return {};
}

std::string Json(const std::string& s)
{
	std::string out = "\"";
	for (unsigned char c : s)
	{
		switch (c)
		{
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20)
				{
					char buf[8];
					std::snprintf(buf, sizeof(buf), "\\u%04x", c);
					out += buf;
				}
				else
					out += static_cast<char>(c);
		}
	}
	return out + "\"";
}

std::string CardsJson(const std::string& dir, const std::string& created)
{
	std::string out = "{\"cards\":[";
	bool first = true;
	for (const CardFile& c : ListCards(dir))
	{
		out += std::string(first ? "" : ",") + "{\"name\":" + Json(c.name) + ",\"bytes\":" + std::to_string(c.bytes) + "}";
		first = false;
	}
	out += "],\"sizes\":[8,16,32,64],\"defaults\":[\"Mcd001.ps2\",\"Mcd002.ps2\"]";
	if (!created.empty())
		out += ",\"created\":" + Json(created);
	return out + "}";
}

// The cover the shelf shows first (vk-285-110: CoverFinder, which also looks on the game's USB drive).
std::string CoverPath(CoverFinder& finder, const GameInfo& g)
{
	return finder.Best(g).path;
}

// A cover the web page may serve: a regular-sized file whose bytes really start as PNG or JPEG. The
// extension alone is not enough here: a link in a covers folder must not turn this endpoint into a way
// to read an unrelated file over the network, and an unbounded read can stall the one server thread.
bool ReadCoverFile(const std::string& path, std::string& out, bool& is_png)
{
	constexpr size_t kMaxCoverBytes = 32u << 20;
	FILE* f = std::fopen(path.c_str(), "rb");
	if (!f)
		return false;
	out.clear();
	char buf[4096]; // small: this runs on the server thread's stack
	bool too_large = false;
	size_t n;
	while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
	{
		if (out.size() + n > kMaxCoverBytes)
		{
			too_large = true;
			break;
		}
		out.append(buf, n);
	}
	std::fclose(f);
	is_png = out.size() >= 8 && std::memcmp(out.data(), "\x89PNG\r\n\x1a\n", 8) == 0;
	const bool is_jpeg = out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xff &&
						 static_cast<unsigned char>(out[1]) == 0xd8 && static_cast<unsigned char>(out[2]) == 0xff;
	return !too_large && (is_png || is_jpeg);
}

std::string KvJson(const IniState& st)
{
	std::string out = "{";
	for (const auto& p : st.kv)
		out += (out.size() > 1 ? "," : "") + Json(p.first) + ":" + Json(p.second);
	return out + "}";
}

std::string IniValueOr(const IniState& state, const std::string& key, const std::string& fallback)
{
	for (const auto& kv : state.kv)
		if (kv.first == key)
			return kv.second;
	return fallback;
}

caliza::settings::RendererKind EffectiveWebRenderer(const IniState& own, const IniState& global)
{
	// ParseIni canonicalizes EmuCore/GS/Renderer to bare Renderer. Match boot's merged-ini
	// precedence: a non-empty effective Caliza/Renderer wins; otherwise numeric 13 is software
	// and numeric 18 is paraLLEl-GS.
	const std::string caliza_renderer = IniValueOr(own, "Caliza/Renderer", IniValueOr(global, "Caliza/Renderer", ""));
	const std::string numeric_renderer = IniValueOr(own, "Renderer", IniValueOr(global, "Renderer", ""));
	return caliza::settings::RendererKindForIniValues(caliza_renderer, numeric_renderer);
}

IniState StateFromLines(const std::vector<IniLine>& lines)
{
	std::string text;
	for (const IniLine& line : lines)
		text += line.raw + "\n";
	return ReadState(text);
}

std::string ResolutionJson(caliza::settings::RendererKind renderer, const IniState& own, const IniState& global)
{
	const std::string upscale = IniValueOr(own, "upscale_multiplier", IniValueOr(global, "upscale_multiplier", "1"));
	const std::string ss = IniValueOr(own, "pgsSuperSampling", IniValueOr(global, "pgsSuperSampling", "0"));
	const caliza::settings::ResolutionPresentationState state = caliza::settings::ResolutionPresentation(renderer, upscale, ss);
	std::string out = "{\"value\":" + Json(state.value) + ",\"custom\":" + (state.custom ? "true" : "false") +
	                  ",\"description\":" + Json(state.description) + ",\"choices\":[";
	for (size_t i = 0; i < state.choices.size(); i++)
		out += (i ? "," : "") + std::string("{\"value\":") + Json(state.choices[i].value) + ",\"label\":" + Json(state.choices[i].label) + "}";
	return out + "]}";
}

std::string ListJson(const std::vector<std::string>& v)
{
	std::string out = "[";
	for (const std::string& s : v)
		out += (out.size() > 1 ? "," : "") + Json(s);
	return out + "]";
}

std::string Stamp()
{
	const long long utc = static_cast<long long>(std::time(nullptr));
	std::tm tm = {};
	if (g_utc_to_local)
	{
		const std::time_t local = static_cast<std::time_t>(g_utc_to_local(utc));
		gmtime_r(&local, &tm);
	}
	else
	{
		const std::time_t t = static_cast<std::time_t>(utc);
		localtime_r(&t, &tm);
	}
	char buf[32];
	std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
	return buf;
}

bool SendAll(int fd, const void* data, size_t size)
{
	const char* p = static_cast<const char*>(data);
#ifdef MSG_NOSIGNAL
	const int flags = MSG_NOSIGNAL;
#else
	const int flags = 0;
#endif
	while (size > 0)
	{
		const ssize_t n = send(fd, p, size, flags);
		if (n <= 0)
		{
			if (n < 0 && errno == EINTR)
				continue;
			return false;
		}
		p += n;
		size -= static_cast<size_t>(n);
	}
	return true;
}

const char* Reason(int status)
{
	switch (status)
	{
		case 200: return "OK";
		case 202:
			return "Accepted";
		case 400: return "Bad Request";
		case 401: return "Unauthorized";
		case 403: return "Forbidden";
		case 409: return "Conflict";
		case 503: return "Service Unavailable";
		case 404: return "Not Found";
		case 405: return "Method Not Allowed";
		case 413: return "Payload Too Large";
		default: return "Internal Server Error";
	}
}

std::string Error(const char* message)
{
	return std::string("{\"error\":") + Json(message) + "}";
}

// ---- Test build 1 (vk-285-55): the logs report.

std::string StampOf(long long utc)
{
	std::tm tm = {};
	if (g_utc_to_local)
	{
		const std::time_t local = static_cast<std::time_t>(g_utc_to_local(utc));
		gmtime_r(&local, &tm);
	}
	else
	{
		const std::time_t t = static_cast<std::time_t>(utc);
		localtime_r(&t, &tm);
	}
	char buf[32];
	std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
	return buf;
}

std::string Human(long long bytes)
{
	char buf[32];
	if (bytes >= 1024 * 1024)
		std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
	else if (bytes >= 1024)
		std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
	else
		std::snprintf(buf, sizeof(buf), "%lld B", bytes);
	return buf;
}

// Up to `cap` bytes of a file: all of it when it fits, else its first `head` bytes and its last
// cap - head, with a line saying how much was cut between them. False when it can't be opened.
bool ReadCapped(const std::string& path, size_t cap, size_t head, std::string& out, long long& size, long long& mtime)
{
	const int fd = open(path.c_str(), O_RDONLY);
	if (fd < 0)
		return false;
	struct stat st = {};
	if (fstat(fd, &st) != 0)
	{
		close(fd);
		return false;
	}
	size = static_cast<long long>(st.st_size);
	mtime = static_cast<long long>(st.st_mtime);
	auto read_at = [&](long long off, size_t n) {
		std::string part(n, '\0');
		size_t got = 0;
		while (got < n)
		{
			const ssize_t r = pread(fd, &part[got], n - got, static_cast<off_t>(off + static_cast<long long>(got)));
			if (r <= 0)
				break;
			got += static_cast<size_t>(r);
		}
		part.resize(got);
		return part;
	};
	if (static_cast<unsigned long long>(size) <= cap)
		out = read_at(0, static_cast<size_t>(size));
	else
	{
		head = std::min(head, cap);
		const size_t tail = cap - head;
		out = read_at(0, head);
		out += "\n[... " + Human(size - static_cast<long long>(cap)) + " cut here ...]\n";
		out += read_at(size - static_cast<long long>(tail), tail);
	}
	close(fd);
	return true;
}

// The names in a folder, sorted, without the dot entries.
std::vector<std::string> ListNames(const std::string& dir)
{
	std::vector<std::string> names;
	if (DIR* d = opendir(dir.c_str()))
	{
		while (const dirent* e = readdir(d))
			if (e->d_name[0] != '.')
				names.push_back(e->d_name);
		closedir(d);
	}
	std::sort(names.begin(), names.end());
	return names;
}

} // namespace

long long (*g_utc_to_local)(long long utc) = nullptr;

void AppendSettingsLog(const std::string& path, const std::string& line)
{
	if (path.empty())
		return;
	static std::mutex s_mutex;
	std::lock_guard<std::mutex> lock(s_mutex);
	struct stat st = {};
	if (stat(path.c_str(), &st) == 0 && st.st_size > 512 * 1024)
	{
		const size_t dot = path.rfind('.');
		const std::string old = dot == std::string::npos ? path + ".1" : path.substr(0, dot) + ".1" + path.substr(dot);
		std::rename(path.c_str(), old.c_str());
	}
	FILE* f = std::fopen(path.c_str(), "a");
	if (!f)
		return;
	std::fprintf(f, "%s  %s\n", Stamp().c_str(), line.c_str());
	std::fclose(f);
}

std::string LocalAddress()
{
	// connect() on a UDP socket sends nothing; it only picks the route, and getsockname() then names
	// the interface address that route leaves from.
	const char* targets[] = {"1.1.1.1", "192.168.1.1", "192.168.0.1", "10.0.0.1", "172.16.0.1"};
	for (const char* t : targets)
	{
		const int s = socket(AF_INET, SOCK_DGRAM, 0);
		if (s < 0)
			return {};
		sockaddr_in to = {};
		to.sin_family = AF_INET;
		to.sin_port = htons(53);
		inet_pton(AF_INET, t, &to.sin_addr);
		std::string out;
		if (connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0)
		{
			sockaddr_in me = {};
			socklen_t len = sizeof(me);
			char buf[INET_ADDRSTRLEN] = {};
			if (getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0 && inet_ntop(AF_INET, &me.sin_addr, buf, sizeof(buf)))
				out = buf;
		}
		close(s);
		if (!out.empty() && out != "0.0.0.0" && out.compare(0, 4, "127.") != 0)
			return out;
	}
	return {};
}

WebServer::~WebServer()
{
	Stop();
}

bool WebServer::Start(const WebConfig& cfg)
{
	m_cfg = cfg;
#ifdef CALIZA_LAB
	m_lab_key.clear();
	m_request_key.clear();
	m_request_until = 0;
	if (FILE* f = std::fopen((cfg.top_dir + "/lab/key").c_str(), "rb"))
	{
		char key[65];
		const size_t size = std::fread(key, 1, sizeof(key), f);
		if (size == 64 && !std::ferror(f))
			m_lab_key.assign(key, size);
		std::fclose(f);
	}
#endif
	if (m_cfg.probe_frames && m_cfg.probe_shelf_frames && m_cfg.probe_running)
	{
		const auto started = std::chrono::system_clock::now().time_since_epoch();
		m_probe_session = std::to_string(getpid()) + "-" +
			std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(started).count());
	}
	else
		m_probe_session.clear();
	for (int i = 0; i < 8 && m_listen < 0; i++)
	{
		const int s = socket(AF_INET, SOCK_STREAM, 0);
		if (s < 0)
		{
			std::printf("[web] socket: errno %d\n", errno);
			return false;
		}
		const int one = 1;
		setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
		setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
		sockaddr_in addr = {};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = htonl(INADDR_ANY);
		addr.sin_port = htons(static_cast<uint16_t>(cfg.port + i));
		if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 && listen(s, 16) == 0)
		{
			m_listen = s;
			m_port = static_cast<uint16_t>(cfg.port + i);
		}
		else
		{
			std::printf("[web] port %d: errno %d\n", cfg.port + i, errno);
			close(s);
		}
	}
	if (m_listen < 0)
		return false;
	m_stop = false;
	// vk-285-113: a thread of its own with a roomy stack. A std::thread's default stack is small on the PS5, and the
	// page's handlers build JSON, read files and parse the game database: a 64 KB array on it ended the app the
	// first time the page opened.
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 1024 * 1024);
	m_thread_started = pthread_create(&m_thread, &attr, &WebServer::ThreadMain, this) == 0;
	pthread_attr_destroy(&attr);
	if (!m_thread_started)
	{
		std::printf("[web] the server thread could not start\n");
		std::fflush(stdout);
		close(m_listen);
		m_listen = -1;
		return false;
	}
#ifdef ORBIS_PS4
	OrbisHelperThreadAdd(m_thread);
#endif
	std::printf("[web] listening on port %u (no key: http://<the console's address>:%u/)\n", static_cast<unsigned>(m_port),
		static_cast<unsigned>(m_port));
	std::fflush(stdout);
	return true;
}

void WebServer::Stop()
{
	if (m_listen < 0 && !m_thread_started && !m_serial_thread_started)
		return;
	bool join_serial = false;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stop = true;
		join_serial = m_serial_thread_started;
		m_serial_thread_started = false;
		m_serial_queue.clear();
		m_serial_inflight.clear();
	}
	m_serial_cv.notify_all();
	if (m_listen >= 0)
	{
		shutdown(m_listen, SHUT_RDWR);
		close(m_listen);
		m_listen = -1;
	}
	if (m_thread_started)
	{
#ifdef ORBIS_PS4
		OrbisHelperThreadRemove(m_thread);
#endif
		pthread_join(m_thread, nullptr);
		m_thread_started = false;
	}
	if (join_serial)
	{
#ifdef ORBIS_PS4
		OrbisHelperThreadRemove(m_serial_thread);
#endif
		pthread_join(m_serial_thread, nullptr);
	}
}

std::string WebServer::LoopbackUrl() const
{
	return "http://127.0.0.1:" + std::to_string(m_port) + "/";
}

void WebServer::RequestStats(uint64_t& count, double& age_s) const
{
	count = m_requests.load(std::memory_order_relaxed);
	const double last = m_last_request.load(std::memory_order_relaxed);
	age_s = last < 0.0 ? -1.0 : Now() - last;
}

void* WebServer::ThreadMain(void* self)
{
#ifdef ORBIS_PS4
	scePthreadSetprio(pthread_self(), 740);
#endif
	static_cast<WebServer*>(self)->Run();
	return nullptr;
}

void* WebServer::SerialThreadMain(void* self)
{
#ifdef ORBIS_PS4
	scePthreadSetprio(pthread_self(), 740);
#endif
	static_cast<WebServer*>(self)->RunSerialWorker();
	return nullptr;
}

void WebServer::EnqueueSerialLocked(const std::string& path, uint64_t bytes, int64_t mtime)
{
	if (m_stop || !m_serial_inflight.insert(path).second)
		return;
	m_serial_queue.push_back({path, bytes, mtime});
	if (!m_serial_thread_started)
	{
		pthread_attr_t attr;
		pthread_attr_init(&attr);
		pthread_attr_setstacksize(&attr, 512 * 1024);
		m_serial_thread_started = pthread_create(&m_serial_thread, &attr, &WebServer::SerialThreadMain, this) == 0;
		pthread_attr_destroy(&attr);
#ifdef ORBIS_PS4
		if (m_serial_thread_started)
			OrbisHelperThreadAdd(m_serial_thread);
#endif
	}
	m_serial_cv.notify_one();
}

void WebServer::RunSerialWorker()
{
	for (;;)
	{
		SerialTask task;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			m_serial_cv.wait(lock, [this] { return m_stop.load() || !m_serial_queue.empty(); });
			if (m_stop && m_serial_queue.empty())
				return;
			task = std::move(m_serial_queue.front());
			m_serial_queue.pop_front();
		}
		if (m_stop)
			return;
		// Open and read the compressed image outside m_mutex so HTTP requests never stall on a slow share.
		const std::string serial = ReadSerial(task.path);
		std::lock_guard<std::mutex> lock(m_mutex);
		m_serial_inflight.erase(task.path);
		if (m_stop)
			return;
		m_serials[task.path] = {task.bytes, task.mtime, serial};
		bool updated = false;
		for (GameInfo& g : m_games)
		{
			if (g.path == task.path && g.bytes == task.bytes)
			{
				g.serial = serial;
				ApplyGameDbTitle(g);
				ReadBadges(g, m_cfg.settings_dir, m_cfg.gs_ini, m_cfg.patches_dir);
				updated = true;
			}
		}
		// Resolving catalog metadata is not a game launch.
		if (updated)
			SortGames(m_games);
	}
}

void WebServer::SetNowPlaying(const std::string& image_path)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_now_playing = image_path.substr(image_path.rfind('/') + 1);
	++m_game_sequence;
}

bool WebServer::Address(std::string& url, std::string& shown) const
{
	url.clear();
	shown.clear();
	if (m_listen < 0 && m_port == 0)
		return false;
	const std::string ip = LocalAddress();
	if (ip.empty())
		return false;
	shown = ip + ":" + std::to_string(m_port);
	url = "http://" + shown + "/";
	return true;
}

void WebServer::Run()
{
	while (!m_stop)
	{
		sockaddr_in peer = {};
		socklen_t len = sizeof(peer);
		const int fd = accept(m_listen, reinterpret_cast<sockaddr*>(&peer), &len);
		if (fd < 0)
		{
			if (m_stop)
				break;
			if (errno != EINTR)
				usleep(100000);
			continue;
		}
		timeval tv = {3, 0};
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#ifdef SO_NOSIGPIPE
		const int one = 1;
		setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
		char ip[INET_ADDRSTRLEN] = {};
		if (!inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip)))
			ip[0] = 0;
		Serve(fd, ip);
		close(fd);
	}
}

void WebServer::Serve(int fd, const char* peer)
{
	// The request: headers up to 16 KiB, a body up to 64 KiB.
	std::string in;
	size_t header_end = std::string::npos;
	char buf[4096];
	while (header_end == std::string::npos && in.size() < 16384)
	{
		const ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n <= 0)
			return;
		in.append(buf, static_cast<size_t>(n));
		header_end = in.find("\r\n\r\n");
	}
	if (header_end == std::string::npos)
		return;
	Request req;
	req.peer = peer ? peer : "";
	size_t content_length = 0;
	{
		const std::string head = in.substr(0, header_end);
		const size_t line_end = head.find("\r\n");
		const std::string first = head.substr(0, line_end);
		const size_t sp1 = first.find(' '), sp2 = first.find(' ', sp1 + 1);
		if (sp1 == std::string::npos || sp2 == std::string::npos)
			return;
		req.method = first.substr(0, sp1);
		const std::string target = first.substr(sp1 + 1, sp2 - sp1 - 1);
		const size_t q = target.find('?');
		req.path = UrlDecode(target.substr(0, q));
		req.query = q == std::string::npos ? std::string() : target.substr(q + 1);
		size_t pos = line_end == std::string::npos ? head.size() : line_end + 2;
		while (pos < head.size())
		{
			size_t e = head.find("\r\n", pos);
			if (e == std::string::npos)
				e = head.size();
			const std::string line = head.substr(pos, e - pos);
			const size_t colon = line.find(':');
			if (colon != std::string::npos)
			{
				const std::string name = Lower(Trim(line.substr(0, colon))), value = Trim(line.substr(colon + 1));
				if (name == "content-length")
					content_length = static_cast<size_t>(std::strtoul(value.c_str(), nullptr, 10));
#ifdef CALIZA_LAB
				else if (name == "x-caliza-key")
					req.token = value;
				else if (name == "x-caliza-session")
					req.lab_session = value;
				else if (name == "x-caliza-run")
					req.lab_run = value;
				else if (name == "x-caliza-supervise")
					req.supervision = value;
				else if (name == "x-caliza-profile-ee")
					req.lab_profile_ee = value == "1";
#endif
				else if (name == "host")
					req.host = Lower(value);
				else if (name == "origin")
					req.origin = Lower(value);
				else if (name == "sec-fetch-site")
					req.fetch_site = Lower(value);
			}
			pos = e + 2;
		}
	}
	Response res;
	if (content_length > 65536)
	{
		res.status = 413;
		res.body = Error("too large");
	}
	else
	{
		req.body = in.substr(header_end + 4);
		while (req.body.size() < content_length)
		{
			const ssize_t n = recv(fd, buf, sizeof(buf), 0);
			if (n <= 0)
				return;
			req.body.append(buf, static_cast<size_t>(n));
		}
		req.body.resize(std::min(req.body.size(), content_length));
		const double t0 = Now();
		m_requests.fetch_add(1, std::memory_order_relaxed);
		m_last_request.store(t0, std::memory_order_relaxed);
		if (m_log_requests.load(std::memory_order_relaxed) > 0 && m_log_requests.fetch_sub(1, std::memory_order_relaxed) > 0)
		{
			std::printf("[web] %s %s from %s\n", req.method.c_str(), req.path.c_str(), req.peer.c_str());
			std::fflush(stdout);
		}
		Route(req, res);
		if (req.method == "POST" || res.status >= 400)
		{
			std::printf("[web] %s %s -> %d (%.0f ms)\n", req.method.c_str(), req.path.c_str(), res.status, (Now() - t0) * 1000.0);
			std::fflush(stdout);
		}
	}
	const size_t size = res.data ? res.size : res.body.size();
	char head[512];
	const int n = std::snprintf(head, sizeof(head),
		"HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: %s\r\n"
		"X-Content-Type-Options: nosniff\r\nConnection: close\r\n",
		res.status, Reason(res.status), res.type.c_str(), size, res.cache.c_str());
	// Test build 1: the logs download is saved as a file, and a few MB over Wi-Fi can take a while.
	std::string header(head, static_cast<size_t>(std::max(n, 0)));
	if (!res.disposition.empty())
		header += "Content-Disposition: " + res.disposition + "\r\n";
	header += "\r\n";
	if (res.send_timeout_s > 0)
	{
		timeval tv = {res.send_timeout_s, 0};
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	}
	if (!SendAll(fd, header.data(), header.size()))
		return;
	if (req.method != "HEAD")
		SendAll(fd, res.data ? static_cast<const void*>(res.data) : static_cast<const void*>(res.body.data()), size);
}

// vk-285-118: a request the page itself made (see Route). The Host is an address (an IPv4 one, or [IPv6], with or without
// the port) or localhost, or absent; the Origin, when there is one, is http:// and that Host; Sec-Fetch-Site isn't
// cross-site. Requests from outside a browser (curl, scripts) carry neither Origin nor Sec-Fetch-Site and pass.
static bool SameSite(const std::string& host, const std::string& origin, const std::string& fetch_site)
{
	if (fetch_site == "cross-site")
		return false;
	if (!host.empty())
	{
		std::string name = host;
		if (name[0] == '[')
			name = name.substr(0, name.find(']') + 1);
		else
			name = name.substr(0, name.find(':'));
		bool address = !name.empty();
		if (name[0] == '[')
			address = name.size() > 2 && name.back() == ']' &&
			          name.find_first_not_of("0123456789abcdef:.", 1) == name.size() - 1;
		else
			address = address && name.find_first_not_of("0123456789.") == std::string::npos;
		if (!address && name != "localhost")
			return false;
	}
	if (!origin.empty() && origin != "http://" + host)
		return false;
	return true;
}

#ifdef CALIZA_LAB
// One bounded read per request keeps the single web worker available for input.
// The first line is the byte position and file size. The payload is raw log data.
static bool LabLog(const std::string& dir, const std::string& query, std::string& body)
{
	const auto source = QueryValue(query, "source");
	const char* name = source == "boot" ? "/boot.log" : source == "emu" ? "/emulog.txt" :
		source == "stderr" ? "/stderr.log" : nullptr;
	const auto offset = QueryValue(query, "offset");
	size_t start = 0;
	const auto parsed = std::from_chars(offset.data(), offset.data() + offset.size(), start);
	if (!name || dir.empty() || parsed.ec != std::errc{} || parsed.ptr != offset.data() + offset.size())
		return false;
	FILE* fp = std::fopen((dir + name).c_str(), "rb");
	if (!fp)
	{
		if (errno != ENOENT)
			return false;
		body = "0 0\n";
		return true;
	}
	const long size = std::fseek(fp, 0, SEEK_END) == 0 ? std::ftell(fp) : -1;
	if (size < 0)
	{
		std::fclose(fp);
		return false;
	}
	if (start > size_t(size))
		start = 0;
	const size_t count = std::min<size_t>(size_t(size) - start, 32768);
	std::string chunk(count, '\0');
	const bool ok = !count || (std::fseek(fp, long(start), SEEK_SET) == 0 &&
		std::fread(chunk.data(), 1, count, fp) == count);
	std::fclose(fp);
	if (ok)
		body = std::to_string(start) + " " + std::to_string(size) + "\n" + chunk;
	return ok;
}

// The console is the only approval surface. Only a short comparison
// code and a generation number reach the menu, never the bearer key.
std::string WebServer::ComputerStatus()
{
	std::lock_guard lock(m_pair_mutex);
	if (caliza::lab::ValidKey(m_lab_key))
		return "connected";
	if (Now() < m_request_until)
		return m_request_code + "/" + std::to_string(m_request_id);
	return "ready";
}

bool WebServer::ConfirmComputer(const std::string& expected)
{
	std::lock_guard lock(m_pair_mutex);
	const std::string dir = m_cfg.top_dir + "/lab";
	const std::string path = dir + "/key";
	struct stat st{};
	if (m_cfg.top_dir.empty() || (mkdir(dir.c_str(), 0700) && errno != EEXIST) ||
		lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode))
		return false;
	if (expected == "connected" && caliza::lab::ValidKey(m_lab_key))
	{
		std::string saved;
		if (!ReadFile(path, saved) || saved != m_lab_key || unlink(path.c_str()))
			return false;
		m_lab_key.clear();
		return true;
	}
	if (!m_lab_key.empty() || Now() >= m_request_until ||
		expected != m_request_code + "/" + std::to_string(m_request_id) ||
		!caliza::lab::ValidKey(m_request_key) || !lstat(path.c_str(), &st) || errno != ENOENT)
		return false;
	if (!WriteFileAtomic(path, m_request_key))
		return false;
	m_lab_key.swap(m_request_key);
	m_request_until = 0;
	return true;
}

void WebServer::RequestComputer(const Request& req, Response& res)
{
	res.status = 403;
	res.body = Error("pairing unavailable");
	if (req.method != "POST" || !req.origin.empty() || !req.fetch_site.empty() || m_probe_session.empty() ||
		req.lab_session != m_probe_session || m_cfg.probe_running() || !caliza::lab::ValidKey(req.token) ||
		req.body.size() != 6 || req.body.find_first_not_of("0123456789") != std::string::npos)
		return;
	std::lock_guard lock(m_pair_mutex);
	if (!m_lab_key.empty())
	{
		if (m_lab_key == req.token)
		{
			res.status = 200;
			res.body = "{\"paired\":true}";
		}
		return;
	}
	if (Now() < m_request_until && (m_request_key != req.token || m_request_code != req.body))
	{
		res.status = 409;
		res.body = Error("another computer is waiting");
		return;
	}
	if (Now() >= m_request_until)
	{
		m_request_key = req.token;
		m_request_code = req.body;
		++m_request_id;
		m_request_until = Now() + 90;
	}
	res.status = 202;
	res.body = "{\"paired\":false}";
}

void WebServer::ApiLab(const Request& req, Response& res)
{
	// Pairing is deliberately out of band. Never echo a key in a URL, log,
	// probe, browser asset or report. Only scripts on a trusted LAN use this.
	bool authorized;
	{
		std::lock_guard lock(m_pair_mutex);
		authorized = caliza::lab::ValidKey(m_lab_key) && req.token == m_lab_key;
	}
	if (!authorized || !req.origin.empty() ||
		!req.fetch_site.empty() || m_probe_session.empty())
	{
		res.status = 403;
		res.body = Error("control access denied");
		return;
	}
	auto& lab = caliza::lab::Instance();
	if (req.method == "GET" && req.path == "/api/lab/status")
	{
		if (req.lab_session == m_probe_session && !req.lab_run.empty())
			lab.Heartbeat(req.lab_run, caliza::lab::Controller::Clock::now());
		ApiProbe(res);
		res.body.pop_back();
		res.body += ",\"lab_protocol\":2,\"supervision\":" +
			Json(lab.Compatibility() ? "compat" : lab.Supervised() ? "gym" : "") +
			",\"pgs\":" + (lab.PGS() ? "true" : "false") +
			",\"profile_ee_requested\":" + (lab.ProfileEE() ? "true" : "false");
		res.body += ",\"run\":" + Json(lab.Run()) + ",\"owned\":" + (lab.Owned() ? "true" : "false") +
			",\"failure\":" + Json(lab.Failure()) + "}";
		return;
	}
	res.status = 409;
	res.body = Error("wrong session, launch or state");
	if (req.lab_session != m_probe_session)
		return;
	res.cache = "no-store";
	if (req.method == "GET" && req.path == "/api/lab/logs")
	{
		if ((!req.lab_run.empty() && req.lab_run != lab.Run()) || !LabLog(m_cfg.logs_dir.empty() ? m_cfg.top_dir : m_cfg.logs_dir, req.query, res.body))
			return;
		res.status = 200;
		res.type = "application/octet-stream";
		return;
	}
	if (req.method == "GET" && req.path == "/api/lab/checkpoint")
	{
		if (!lab.Owned() || req.lab_run != lab.Run())
			return;
		const auto job = lab.LastCheckpoint();
		res.status = 200;
		res.body = "{\"id\":" + std::to_string(job.id) + ",\"pending\":" + (job.pending ? "true" : "false") +
			",\"error\":" + Json(job.error) + "}";
		return;
	}
	if (req.method == "GET" && req.path == "/api/lab/games")
	{
		caliza::Snapshot snapshot;
		if (!lab.Catalog(snapshot))
			return;
		res.status = 200;
		const bool scanning = snapshot.scan.state == caliza::ScanState::Scanning ||
			snapshot.scan.state == caliza::ScanState::Cancelling;
		res.body = std::string("{\"scanning\":") + (scanning ? "true" : "false") +
			",\"scan_error\":" + Json(snapshot.scan.error) + ",\"games\":[";
		bool first = true;
		for (const auto& game : snapshot.games)
		{
			if (game.hidden || !game.can_launch || game.damaged)
				continue;
			if (!first)
				res.body += ',';
			first = false;
			res.body += "{\"id\":" + Json(game.id) + ",\"serial\":" + Json(game.serial) +
				",\"title\":" + Json(game.title) + "}";
		}
		res.body += "]}";
		return;
	}
	if (req.method == "GET" && req.path == "/api/lab/frame")
	{
		std::string image;
		if (!lab.ReadFrame(req.lab_run, image))
			return;
		if (image.empty())
		{
			res.status = 503;
			res.body = Error("renderer returned no image");
			return;
		}
		res.status = 200;
		res.type = "image/x-portable-pixmap";
		res.body = std::move(image);
		return;
	}
	if (req.method != "POST")
		return;
	if ((req.path == "/api/lab/save" || req.path == "/api/lab/load") && m_cfg.probe_running())
	{
		const auto id = lab.RequestCheckpoint(req.lab_run, req.path == "/api/lab/save", req.body);
		if (id)
		{
			res.status = 202;
			res.body = "{\"accepted\":true,\"id\":" + std::to_string(id) + "}";
		}
		return;
	}
	bool queued = false;
	if (req.path == "/api/lab/launch")
		queued = lab.Launch(req.body, req.lab_run, false, req.supervision, req.lab_profile_ee);
	else if (req.path == "/api/lab/launch-card" && caliza::lab::ValidKey(req.lab_run))
	{
		// The catalog ID stays the only request body. Never accept a card path.
		const std::string dir = m_cfg.top_dir + "/lab/cards";
		struct stat st{};
		if (!lstat(dir.c_str(), &st) && S_ISDIR(st.st_mode) &&
			!lstat((dir + "/" + req.lab_run + ".ps2").c_str(), &st) && S_ISREG(st.st_mode) &&
			(st.st_size == 8 * 1024 * 2 * 528 || st.st_size == 16 * 1024 * 2 * 528))
			queued = lab.Launch(req.body, req.lab_run, true, req.supervision, req.lab_profile_ee);
	}
	else if (req.path == "/api/lab/exit" && req.body == "exit-menu")
		queued = lab.ExitMenu();
	else if (req.path == "/api/lab/return" && req.body == "return-to-library")
		queued = lab.Return(req.lab_run);
	else if (req.path == "/api/lab/pad" && m_cfg.probe_running())
		queued = lab.Press(req.lab_run, req.body);
	else if (req.path == "/api/lab/frame" && m_cfg.probe_running())
		queued = lab.RequestFrame(req.lab_run);
	if (queued)
	{
		res.status = 202;
		res.body = "{\"accepted\":true}";
	}
}
#endif

void WebServer::Route(const Request& req, Response& res)
{
	// The page and what it loads are served to anyone: they hold no data.
	if (req.method == "GET" || req.method == "HEAD")
		for (const WebAsset& a : m_cfg.assets)
			if (a.path == req.path)
			{
				res.type = a.type;
				{
					res.data = a.data;
					res.size = a.size;
				}
				res.cache = a.path == "/" ? "no-cache" : "max-age=86400";
				return;
			}
	if (req.path.compare(0, 5, "/api/") != 0)
	{
		res.status = 404;
		res.body = Error("not found");
		return;
	}
	// vk-285-118: no key (the console's address is enough). What keeps another web site open on the phone from reading or
	// changing the settings is what its requests carry: from a page of another site, an Origin that isn't this address, or
	// Sec-Fetch-Site: cross-site; from a site that points its own name at the console (DNS rebinding), that name as the Host.
	if (!SameSite(req.host, req.origin, req.fetch_site))
	{
		res.status = 403;
		res.body = Error("open the console's address itself: http://<its IP>:<port>/");
		std::printf("[web] %s %s refused: from another site (Host \"%s\", Origin \"%s\", Sec-Fetch-Site \"%s\")\n", req.method.c_str(),
			req.path.c_str(), req.host.c_str(), req.origin.c_str(), req.fetch_site.c_str());
		return;
	}
#ifdef CALIZA_LAB
	if (req.path == "/api/control/pair")
		return RequestComputer(req, res);
	if (req.path.compare(0, 13, "/api/control/") == 0)
	{
		Request compatible = req;
		compatible.path = "/api/lab/" + req.path.substr(13);
		return ApiLab(compatible, res);
	}
	if (req.path.compare(0, 9, "/api/lab/") == 0)
		return ApiLab(req, res);
#endif
	if (req.path == "/api/state" && req.method == "GET")
		ApiState(res);
	else if (req.path == "/api/probe" && req.method == "GET" && !m_probe_session.empty())
		ApiProbe(res);
	else if (req.path == "/api/achievements" && req.method == "GET")
		ApiAchievements(res);
	else if (req.path == "/api/achievement-badge" && req.method == "GET")
		ApiAchievementBadge(req, res);
	else if (req.path == "/api/games" && req.method == "GET")
		ApiGames(res);
	else if (req.path == "/api/cover" && req.method == "GET")
		ApiCover(req, res);
	else if (req.path == "/api/settings" && req.method == "GET")
		ApiSettings(req, res);
	else if (req.path == "/api/settings" && req.method == "POST")
		ApiSave(req, res);
	else if (req.path == "/api/report" && (req.method == "GET" || req.method == "HEAD"))
		ApiReport(req, res);
	else if (req.path == "/api/discs" && req.method == "GET") // vk-285-139
		ApiDiscs(res);
	else if (req.path == "/api/disc" && req.method == "POST")
		ApiDisc(req, res);
	else if (req.path == "/api/note" && req.method == "POST")
		ApiNote(req, res);
	else if (req.path == "/api/memcards" && req.method == "GET")
		ApiMemcards(res);
	else if (req.path == "/api/memcards" && req.method == "POST")
		ApiMemcardCreate(req, res);
	else
	{
		res.status = req.method == "GET" || req.method == "POST" ? 404 : 405;
		res.body = Error("not found");
	}
}

namespace
{
bool IsCompressedImagePath(const std::string& path)
{
	if (path.size() < 4)
		return false;
	const std::string ext = Lower(path.substr(path.size() - 4));
	return ext == ".chd" || ext == ".cso" || ext == ".zso";
}
} // namespace

std::vector<GameInfo> WebServer::Games()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (Now() - m_games_time > 10.0) // a game copied in shows up within seconds
	{
		m_games = ScanGames(m_cfg.game_dirs);
		for (GameInfo& g : m_games)
		{
			// Key by (size, mtime) so a same-size replacement refreshes its serial; compressed images hit
			// fe::LookupCachedSerial non-blockingly and defer any uncached first open to the background worker
			// so the HTTP request thread never stalls on a slow USB or network CHD.
			struct stat st = {};
			const int64_t mtime = stat(g.path.c_str(), &st) == 0 ? static_cast<int64_t>(st.st_mtime) : 0;
			const auto it = m_serials.find(g.path);
			if (it != m_serials.end() && it->second.bytes == g.bytes && it->second.mtime == mtime)
				g.serial = it->second.serial;
			else if (IsCompressedImagePath(g.path))
			{
				std::string cached;
				if (LookupCachedSerial(g.path, cached))
				{
					g.serial = cached;
					m_serials[g.path] = {g.bytes, mtime, g.serial};
				}
				else
				{
					g.serial.clear();
					EnqueueSerialLocked(g.path, g.bytes, mtime);
				}
			}
			else
			{
				g.serial = ReadSerial(g.path);
				m_serials[g.path] = {g.bytes, mtime, g.serial};
			}
			ApplyGameDbTitle(g); // vk-285-113: the game's name from the game database, as on the shelf
			ReadBadges(g, m_cfg.settings_dir, m_cfg.gs_ini, m_cfg.patches_dir);
		}
		SortGames(m_games);
		m_games_time = Now();
	}
	return m_games;
}

CoverFinder& WebServer::Covers()
{
	if (!m_covers || Now() - m_covers_time > 10.0) // a picture copied in shows up within seconds
	{
		std::string manual_dir = m_cfg.covers_dir;
		std::string text;
		if (!m_cfg.gs_ini.empty() && settings::ReadFile(m_cfg.gs_ini, text))
		{
			for (const settings::IniLine& line : settings::ParseIni(text))
				if (line.kv && line.key == "Caliza/CoversDir" && !line.value.empty())
					manual_dir = line.value;
		}
		m_covers = std::make_unique<CoverFinder>(manual_dir, m_cfg.cache_dir);
		m_covers_time = Now();
	}
	return *m_covers;
}

const GameInfo* WebServer::FindGame(const std::string& id, std::vector<GameInfo>& games)
{
	games = Games();
	for (const GameInfo& g : games)
		if (g.file == id)
			return &g;
	return nullptr;
}

void WebServer::ApiState(Response& res)
{
	// Share the console catalog and its file overrides with the web browser (AI-assisted).
	std::string strings = "{";
	for (int i = static_cast<int>(Str::Achievements); i < static_cast<int>(Str::Count); ++i)
	{
		const auto id = static_cast<Str>(i);
		if (strings.size() > 1)
			strings += ',';
		strings += Json(Key(id)) + ":" + Json(Tr(id));
	}
	strings += "}";
	std::string playing;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		playing = m_now_playing;
	}
	std::string game = "null";
	if (!playing.empty())
	{
		std::vector<GameInfo> games;
		if (const GameInfo* g = FindGame(playing, games))
			game = "{\"id\":" + Json(g->file) + ",\"title\":" + Json(g->title) + ",\"serial\":" + Json(g->serial) + "}";
		else
			game = "{\"id\":" + Json(playing) + ",\"title\":" + Json(playing) + ",\"serial\":\"\"}";
	}
	res.body = "{\"app\":\"Caliza\",\"build\":" + Json(m_cfg.build_tag) + ",\"test\":" + std::to_string(m_cfg.test_build) +
		       ",\"language\":" + Json(LanguageCode()) + ",\"strings\":" + strings + ",\"mode\":" + Json(playing.empty() ? "menu" : "game") + ",\"playing\":" + game + "}";
}

void WebServer::ApiProbe(Response& res)
{
	bool game;
	uint64_t game_sequence;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		game = !m_now_playing.empty();
		game_sequence = m_game_sequence;
	}
	res.cache = "no-store";
	std::string elf;
	if (m_cfg.probe_elf_crc)
	{
		char crc[9];
		std::snprintf(crc, sizeof(crc), "%08X", game ? m_cfg.probe_elf_crc() : 0u);
		elf = ",\"elf_crc\":" + Json(crc);
	}
	res.body = "{\"build\":" + Json(m_cfg.build_tag) + ",\"session\":" + Json(m_probe_session) +
		",\"mode\":" + Json(game ? "game" : "menu") +
		",\"vm_running\":" + (m_cfg.probe_running() ? "true" : "false") +
		",\"game_sequence\":" + std::to_string(game_sequence) + elf +
		",\"frames\":" + std::to_string(m_cfg.probe_frames()) +
		",\"shelf_frames\":" + std::to_string(m_cfg.probe_shelf_frames()) +
#ifdef CALIZA_LAB
		",\"control\":true"
#endif
		"}";
}

void WebServer::ApiGames(Response& res)
{
	std::string playing;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		playing = m_now_playing;
	}
	std::string out = "[";
	CoverFinder& finder = Covers();
	for (const GameInfo& g : Games())
	{
		if (out.size() > 1)
			out += ",";
		std::string badges = "[";
		for (const std::string& b : g.badges)
			badges += (badges.size() > 1 ? "," : "") + Json(b);
		badges += "]";
		out += "{\"id\":" + Json(g.file) + ",\"title\":" + Json(g.title) + ",\"region\":" + Json(g.region) +
		       ",\"serial\":" + Json(g.serial) + ",\"size\":" + std::to_string(g.bytes) + ",\"badges\":" + badges +
		       ",\"cover\":" + (CoverPath(finder, g).empty() ? "false" : "true") +
		       ",\"settings\":" + (Exists(GameSettingsPath(m_cfg.settings_dir, g.serial, g.stem)) ? "true" : "false") +
		       ",\"playing\":" + (g.file == playing ? "true" : "false") + "}";
	}
	res.body = out + "]";
}

// In-game achievements share the settings page's same-site checks (AI-assisted).
void WebServer::ApiAchievements(Response& res)
{
	std::string playing;
	{
		std::lock_guard lock(m_mutex);
		playing = m_now_playing;
	}
	GameAchievementsState snapshot;
	if (playing.empty())
		snapshot.message = Tr(Str::AchievementStartGame);
	else if (!m_cfg.achievements)
		snapshot.message = Tr(Str::AchievementUnavailable);
	else
		snapshot = m_cfg.achievements();
	std::string out = "{\"game_id\":" + std::to_string(snapshot.game_id) + ",\"title\":" + Json(snapshot.title) +
		              ",\"playing\":" + Json(playing) + ",\"busy\":" + (snapshot.busy ? "true" : "false") +
		              ",\"message\":" + Json(snapshot.message) + ",\"entries\":[";
	for (size_t i = 0; i < snapshot.entries.size(); ++i)
	{
		const auto& entry = snapshot.entries[i];
		if (i)
			out += ',';
		out += "{\"id\":" + std::to_string(entry.id) + ",\"points\":" + std::to_string(entry.points) +
			   ",\"unlocked\":" + (entry.unlocked ? "true" : "false") + ",\"title\":" + Json(entry.title) +
			   ",\"description\":" + Json(entry.description) + "}";
	}
	res.body = out + "]}";
}
void WebServer::ApiAchievementBadge(const Request& req, Response& res)
{
	const std::string id_text = QueryValue(req.query, "id");
	char* end = nullptr;
	const unsigned long long id = std::strtoull(id_text.c_str(), &end, 10);
	if (id_text.empty() || id_text.find_first_not_of("0123456789") != std::string::npos || !end || *end || !id || id > UINT32_MAX)
	{
		res.status = 400;
		res.body = Error("invalid achievement ID");
		return;
	}
	std::string playing;
	{
		std::lock_guard lock(m_mutex);
		playing = m_now_playing;
	}
	if (playing.empty() || !m_cfg.achievement_badge)
	{
		res.status = 404;
		res.body = Error("no active achievement image");
		return;
	}
	const auto bytes = m_cfg.achievement_badge(static_cast<uint32_t>(id));
	if (bytes.size() < 8 || bytes.size() > 256 * 1024 || std::memcmp(bytes.data(), "\x89PNG\r\n\x1a\n", 8) != 0)
	{
		res.status = 202;
		res.body = Error("image is loading or unavailable");
		return;
	}
	res.type = "image/png";
	res.body.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	res.cache = "private, max-age=60";
}

void WebServer::ApiCover(const Request& req, Response& res)
{
	std::vector<GameInfo> games;
	const GameInfo* g = FindGame(QueryValue(req.query, "id"), games);
	const std::string path = g ? CoverPath(Covers(), *g) : std::string();
	bool is_png = false;
	if (path.empty() || !ReadCoverFile(path, res.body, is_png))
	{
		res.status = 404;
		res.body = Error("no cover");
		return;
	}
	res.type = is_png ? "image/png" : "image/jpeg";
	res.cache = "private, max-age=600";
}

// {"id", "title", "serial", "file", "exists", "values": {key: value}, "global": {key: value},
//  "patches": [{"name", "file", "description", "enabled"}],
//  "modern_controls": [{"name", "file", "description", "enabled", "kind": "patch"|"cheat"}],
//  "recommended": {"found", "values": {key: value}, "patches": [name]}, "is_recommended"}.
// id "@global" is gs.ini itself. "recommended" is the game's presets.ini section (vk-285-51); a game
// without one is recommended to follow gs.ini, so its "values" are empty. A group fe::IsModernControlsGroup
// recognizes (docs/research/modern-controls.md) is listed in "modern_controls" instead of "patches"/"cheats",
// the same reclassification the native settings page applies (console_backend.cpp BuildPatchAndCheatRows); an
// orphaned enabled group (file gone) stays in "patches"/"cheats" either way, since no file means no match.
void WebServer::ApiSettings(const Request& req, Response& res)
{
	std::lock_guard<std::recursive_mutex> mutation_lock(fe::settings::MutationMutex());
	const std::string id = QueryValue(req.query, "id");
	std::vector<GameInfo> games;
	const GameInfo* g = nullptr;
	std::string path = m_cfg.gs_ini;
	if (id != "@global")
	{
		g = FindGame(id, games);
		if (!g)
		{
			res.status = 404;
			res.body = Error("no such game");
			return;
		}
		path = GameSettingsPath(m_cfg.settings_dir, g->serial, g->stem);
	}
	std::string text, global_text, preset;
	ReadFile(path, text);
	const IniState own = ReadState(text);
	if (g)
		ReadFile(m_cfg.gs_ini, global_text);
	const IniState global_state = ReadState(global_text);
	const caliza::settings::RendererKind renderer = EffectiveWebRenderer(own, global_state);
	const bool has_preset = PresetSection(m_cfg.presets, g ? g->serial : std::string("@global"), preset);
	const IniState rec = ReadState(FilterPresetForPlatform(preset));
	const std::vector<std::string>& enabled = own.enabled;
	const std::vector<std::string>& cheats_on = own.cheats; // 2026-10-08
	const size_t slash = path.rfind('/');
	const std::string file_label = g ? ("settings/" + (slash == std::string::npos ? path : path.substr(slash + 1))) : "gs.ini";
	std::string out = "{\"id\":" + Json(id) + ",\"title\":" + Json(g ? g->title : "All games") + ",\"serial\":" +
	                  Json(g ? g->serial : "") + ",\"file\":" + Json(file_label) +
	                  ",\"exists\":" + (Exists(path) ? "true" : "false") + ",\"values\":" + KvJson(own);
	out += ",\"global\":" + (g ? KvJson(global_state) : std::string("{}"));
	out += std::string(",\"recommended\":{\"found\":") + (has_preset ? "true" : "false") + ",\"values\":" + KvJson(rec) +
	       ",\"patches\":" + ListJson(rec.enabled) + "}";
	out += std::string(",\"is_recommended\":") + ((has_preset || g) && SameState(own, rec) ? "true" : "false");
	out += ",\"renderer\":" + Json(caliza::settings::RendererKindName(renderer));
	out += ",\"resolution\":" + ResolutionJson(renderer, own, global_state);
	out += ",\"schema\":" + caliza::settings::RegistryToJson(true);
	// Builds one of "patches"/"cheats": every group in dir, minus the ones fe::IsModernControlsGroup claims for
	// modern_entries (tagged with kind_tag there instead), plus any enabled-but-fileless orphan by name (a
	// missing file has nothing for the heuristic to re-match, so an orphan always stays in its original list).
	std::vector<std::string> modern_entries;
	auto AppendGroups = [&](const std::string& dir, const std::vector<std::string>& enabled_list, const char* orphan_hint,
	                        const char* kind_tag) {
		std::string json = "[";
		bool first = true;
		if (g)
		{
			const std::vector<PatchGroup> groups = PatchGroups(dir, g->serial);
			for (const PatchGroup& p : groups)
			{
				const bool on = std::find(enabled_list.begin(), enabled_list.end(), p.name) != enabled_list.end();
				std::string entry = "{\"name\":" + Json(p.name) + ",\"file\":" + Json(p.file) +
				                     ",\"description\":" + Json(p.description) + ",\"enabled\":" + (on ? "true" : "false");
				if (fe::IsModernControlsGroup(p.name))
				{
					modern_entries.push_back(entry + ",\"kind\":" + Json(kind_tag) + "}");
					continue;
				}
				json += std::string(first ? "" : ",") + entry + "}";
				first = false;
			}
			// An enabled group whose file is gone still shows, so it can be turned off.
			for (const std::string& e : enabled_list)
			{
				bool listed = false;
				for (const PatchGroup& p : groups)
					listed = listed || p.name == e;
				if (!listed)
				{
					json += std::string(first ? "" : ",") + "{\"name\":" + Json(e) + ",\"file\":\"\",\"description\":" +
					        Json(orphan_hint) + ",\"enabled\":true}";
					first = false;
				}
			}
		}
		return json + "]";
	};
	out += ",\"patches\":" + AppendGroups(m_cfg.patches_dir, enabled, "no patch file has this group", "patch");
	// 2026-10-08 (AI-assisted): the game's cheat groups, the same way (only where the app has a cheats folder, so a page from
	// before answers as it did).
	if (!m_cfg.cheats_dir.empty())
		out += ",\"cheats\":" + AppendGroups(m_cfg.cheats_dir, cheats_on, "no cheat file has this group", "cheat");
	out += ",\"modern_controls\":[";
	for (size_t i = 0; i < modern_entries.size(); i++)
		out += (i ? "," : "") + modern_entries[i];
	out += "]";
	// The panel may echo these defaults in a save. Only send editable keys;
	// the server restores internal renderer fixes from the database itself.
	if (g)
	{
		auto fixes = ManualFixSettings(g->serial);
		fixes.erase(std::remove_if(fixes.begin(), fixes.end(), [](const auto& fix) {
			const auto* def = caliza::settings::FindSettingByKey(fix.first);
			return !def || !def->manual_hardware_fix || !caliza::settings::ValidateValue(*def, fix.second).ok;
		}), fixes.end());
		if (!fixes.empty())
		{
			out += ",\"gamefixes\":{";
			for (size_t i = 0; i < fixes.size(); i++)
				out += std::string(i ? "," : "") + Json(fixes[i].first) + ":" + Json(fixes[i].second);
			out += "}";
		}
	}
	res.body = out + "}";
}

// The body is one change a line: "set <key>=<value>", "unset <key>", "patch+ <group>" or
// "patch- <group>". Comments and other lines in the file stay as they are.
void WebServer::ApiSave(const Request& req, Response& res)
{
	std::lock_guard<std::recursive_mutex> mutation_lock(fe::settings::MutationMutex());
	const std::string id = QueryValue(req.query, "id");
	std::vector<GameInfo> games;
	const GameInfo* g = nullptr;
	std::string path = m_cfg.gs_ini;
	if (id != "@global")
	{
		g = FindGame(id, games);
		if (!g)
		{
			res.status = 404;
			res.body = Error("no such game");
			return;
		}
		path = GameSettingsPath(m_cfg.settings_dir, g->serial, g->stem);
	}
	if (Trim(req.body) == "recommended")
	{
		ApiRecommended(req, g, path, res);
		return;
	}
	std::string text;
	const bool existed = ReadFile(path, text);
	const IniState before = ReadState(text);
	std::string web_global_text;
	if (g)
		ReadFile(m_cfg.gs_ini, web_global_text);
	const IniState web_global_before = ReadState(web_global_text);
	const auto is_coordinated_hidden_key = [](const std::string& k) {
		return k == "MemoryCards/Slot1_Enable" || k == "MemoryCards/Slot2_Enable" || k == "EmuCore/EnableCheats";
	};
	std::vector<IniLine> lines = ParseIni(text);
	if (!existed && g)
	{
		IniLine header;
		header.raw = "# " + g->title + (g->serial.empty() ? std::string() : " (" + g->serial + ")") + ": written by the Caliza settings page";
		lines.push_back(header);
	}
	int changes = 0;
	size_t pos = 0;
	while (pos < req.body.size())
	{
		size_t nl = req.body.find('\n', pos);
		if (nl == std::string::npos)
			nl = req.body.size();
		const std::string cmd = Trim(req.body.substr(pos, nl - pos));
		pos = nl + 1;
		if (cmd.empty())
			continue;
		const size_t sp = cmd.find(' ');
		const std::string verb = cmd.substr(0, sp), arg = sp == std::string::npos ? std::string() : Trim(cmd.substr(sp + 1));
		if (verb == "set")
		{
			const size_t eq = arg.find('=');
			const std::string key = CanonKey(arg.substr(0, eq)), value = eq == std::string::npos ? "" : Trim(arg.substr(eq + 1));
			if (eq == std::string::npos || !SafeKey(key) || !SafeValue(value))
			{
				res.status = 400;
				res.body = Error(("bad setting: " + arg).c_str());
				return;
			}
			// Batch lines are applied in order. Re-read the in-memory file now, not the pre-batch
			// state, so a renderer change or unset earlier in this same POST controls validation and translation.
			const IniState current_lines = StateFromLines(lines);
			const caliza::settings::RendererKind current_renderer = EffectiveWebRenderer(current_lines, g ? web_global_before : current_lines);
			const caliza::settings::SettingDef* def = caliza::settings::FindSettingByKey(key);
			if (!def)
			{
				res.status = 400;
				res.body = Error(("unknown setting: " + key).c_str());
				return;
			}
			if (!caliza::settings::HasScope(def->scopes, g ? caliza::settings::ScopeMask::Game : caliza::settings::ScopeMask::Global))
			{
				res.status = 400;
				res.body = Error(("setting not available in this scope: " + key).c_str());
				return;
			}
			if ((def->presentation == caliza::settings::Presentation::Hidden ||
					def->ui_tier == caliza::settings::UiTier::Hidden) &&
				!is_coordinated_hidden_key(def->compatibility_key))
			{
				res.status = 400;
				res.body = Error(("setting is hidden or unvalidated: " + def->compatibility_key).c_str());
				return;
			}
			if (!caliza::settings::HasRenderer(def->renderer_mask, caliza::settings::RendererMaskFor(current_renderer)))
			{
				res.status = 400;
				res.body = Error(("setting does not apply to the active renderer: " + def->compatibility_key).c_str());
				return;
			}
			const caliza::settings::ValidationResult validation = caliza::settings::ValidateValue(*def, value);
			if (!validation.ok)
			{
				res.status = 400;
				res.body = Error((validation.error.empty() ? ("bad setting: " + arg) : (key + ": " + validation.error)).c_str());
				return;
			}
			std::vector<std::pair<std::string, std::string>> writes{{def->compatibility_key, validation.normalized}};
			if (g && (def->manual_hardware_fix || def->manual_hardware_fix_master))
			{
				writes = caliza::settings::ManualFixWrites(*def, validation.normalized, current_lines.kv,
					web_global_before.kv, ManualFixSettings(g->serial));
			}
			else if (def->compatibility_key == "upscale_multiplier")
			{
				caliza::settings::ResolutionWrite resolution_write;
				std::string translate_error;
				if (!caliza::settings::ResolutionWriteForRenderer(current_renderer, validation.normalized, &resolution_write, &translate_error))
				{
					res.status = 400;
					res.body = Error((translate_error.empty() ? ("bad setting: " + arg) : translate_error).c_str());
					return;
				}
				writes = {{"upscale_multiplier", resolution_write.upscale_multiplier}};
				if (resolution_write.write_pgs_super_sampling)
					writes.push_back({"pgsSuperSampling", resolution_write.pgs_super_sampling});
			}
			for (const auto& write : writes)
			{
				bool placed = false;
				for (size_t i = 0; i < lines.size();)
				{
					if (lines[i].kv && lines[i].key == write.first)
					{
						if (!placed)
						{
							lines[i].raw = write.first + "=" + write.second;
							lines[i].value = write.second;
							placed = true;
							i++;
						}
						else
							lines.erase(lines.begin() + static_cast<long>(i)); // one line a key
					}
					else
						i++;
				}
				if (!placed)
				{
					IniLine l;
					l.raw = write.first + "=" + write.second;
					l.key = write.first;
					l.value = write.second;
					l.kv = true;
					lines.push_back(l);
				}
			}
			changes++;
		}
		else if (verb == "unset")
		{
			const std::string key = CanonKey(arg);
			if (!SafeKey(key))
			{
				res.status = 400;
				res.body = Error(("bad setting: " + arg).c_str());
				return;
			}
			lines.erase(std::remove_if(lines.begin(), lines.end(), [&](const IniLine& l) { return l.kv && l.key == key; }), lines.end());
			if (key == "upscale_multiplier")
				lines.erase(std::remove_if(lines.begin(), lines.end(), [&](const IniLine& l) { return l.kv && l.key == "pgsSuperSampling"; }), lines.end());

			changes++;
		}
		else if ((verb == "patch+" || verb == "patch-" || verb == "cheat+" || verb == "cheat-") && g)
		{
			if (arg.empty() || arg.size() > 100 || !SafeValue(arg))
			{
				res.status = 400;
				res.body = Error("bad patch name");
				return;
			}
			// 2026-10-08: cheat+/cheat- the same way, on Cheats/Enable lines.
			const bool cheat = verb[0] == 'c';
			const std::string list_key = cheat ? "Cheats/Enable" : "Patches/Enable";
			const bool on = verb.back() == '+';
			bool present = false;
			for (const IniLine& l : lines)
				present = present || (l.kv && l.key == list_key && l.value == arg);
			if (on && !present)
			{
				IniLine l;
				l.raw = list_key + "=" + arg;
				l.key = list_key;
				l.value = arg;
				l.kv = true;
				lines.push_back(l);
			}
			else if (!on)
				lines.erase(std::remove_if(lines.begin(), lines.end(),
								[&](const IniLine& l) { return l.kv && l.key == list_key && l.value == arg; }),
					lines.end());
			changes++;
		}
		else
		{
			res.status = 400;
			res.body = Error(("unknown change: " + cmd).c_str());
			return;
		}
	}
	std::string out;
	for (const IniLine& l : lines)
		out += l.raw + "\n";
	if (!WriteFileAtomic(path, out))
	{
		res.status = 500;
		res.body = Error("could not write the settings file");
		std::printf("[web] writing %s failed (errno %d)\n", path.c_str(), errno);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_games_time = -1e9; // the badges may have changed
	}
	std::printf("[web] %s: %d change(s)\n", path.c_str(), changes);
	std::fflush(stdout);
	const std::string what = DescribeChanges(before, ReadState(out));
	Log(req, (g ? "settings/" + g->stem + ".ini" : std::string("gs.ini")) + ": " + (what.empty() ? std::string("no change") : what));
	Request again = req;
	ApiSettings(again, res);
}

// vk-285-51: the Recommended button. The file becomes the game's presets.ini section (gs.ini gets
// [@global]); a game without a section gets a file with no values, so it follows gs.ini. What was
// there before is kept in <file>.before-recommended.
void WebServer::ApiRecommended(const Request& req, const GameInfo* g, const std::string& path, Response& res)
{
	std::lock_guard<std::recursive_mutex> mutation_lock(fe::settings::MutationMutex());
	std::string preset;
	const bool has = PresetSection(m_cfg.presets, g ? g->serial : std::string("@global"), preset);
	if (!g && !has)
	{
		res.status = 404;
		res.body = Error("this build has no recommended settings for all games");
		return;
	}
	preset = FilterPresetForPlatform(preset);
	std::string header = g ? "# " + g->title + (g->serial.empty() ? std::string() : " (" + g->serial + ")") : std::string("# All games");
	header += has ? ": Caliza's recommended settings, restored by the settings page" :
	                ": no settings of its own, so it follows the settings for all games (restored by the settings page)";
	std::string old;
	const bool existed = ReadFile(path, old);
	if (existed && !WriteFileAtomic(path + ".before-recommended", old))
		std::printf("[web] could not keep a copy of %s (errno %d)\n", path.c_str(), errno);
	std::string text = header + "\n" + preset;
	// vk-285-110: the player's own choices (Caliza/, MemoryCards/ and the PS4 MTVU knobs) stay.
	if (existed)
	{
		std::string keep;
		for (const auto& kv : ReadState(old).kv)
			if (IsPlayerKey(kv.first))
				keep += kv.first + "=" + kv.second + "\n";
		if (!keep.empty())
			text += (text.empty() || text.back() == '\n' ? "" : "\n") + keep;
	}
	if (!WriteFileAtomic(path, text))
	{
		res.status = 500;
		res.body = Error("could not write the settings file");
		std::printf("[web] writing %s failed (errno %d)\n", path.c_str(), errno);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_games_time = -1e9;
	}
	std::printf("[web] %s: recommended settings\n", path.c_str());
	std::fflush(stdout);
	const std::string what = DescribeChanges(ReadState(old), ReadState(text));
	const std::string name = g ? "settings/" + g->stem + ".ini" : std::string("gs.ini");
	Log(req, name + ": recommended settings" + (has ? "" : " (follows all games)") + (what.empty() ? std::string(", no change") : ": " + what) +
	             (existed ? "; the old file is " + name + ".before-recommended" : std::string()));
	Request again = req;
	ApiSettings(again, res);
}

// Test build 1 (vk-285-55): everything a tester's report needs, as one text file: the settings log
// (the timeline), this session's logs and the two sessions' before it (after a crash the app is
// started again, so the crashed session is the one before), the GPU hang dump, the settings files,
// the switches and the game list. Long logs keep their start and their end; the whole stays under
// about 8 MB, which a Discord upload takes.
void WebServer::ApiReport(const Request& req, Response& res)
{
	const double t0 = Now();
	std::string playing;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		playing = m_now_playing;
	}
	std::string out;
	out.reserve(1 << 20);
	out += "Caliza logs report\n";
	out += m_cfg.report_header;
	out += "Made: " + Stamp() + " (the console's clock)\n";
	out += "Now: " + (playing.empty() ? std::string("on the shelf") : "playing " + playing) + "\n";
	out += "Sections: settings.log (the timeline), then boot.log, emulog.txt and stderr.log for this session and the\n"
	       "two before it, the GPU hang dump, the settings files, the switches and the game list. Long logs keep\n"
	       "their start and their end.\n";

	auto section = [&](const std::string& path, const std::string& what, size_t cap, size_t head) {
		std::string text;
		long long size = 0, mtime = 0;
		std::string name = path;
		if (!m_cfg.top_dir.empty() && name.compare(0, m_cfg.top_dir.size() + 1, m_cfg.top_dir + "/") == 0)
			name.erase(0, m_cfg.top_dir.size() + 1);
		if (!ReadCapped(path, cap, head, text, size, mtime))
		{
			out += "\n===== " + name + " (" + what + "): not there =====\n";
			return;
		}
		out += "\n===== " + name + " (" + what + "): " + Human(size) + ", last written " + StampOf(mtime) + " =====\n";
		out += text;
		if (!text.empty() && text.back() != '\n')
			out += "\n";
		out += "===== end of " + name + " =====\n";
	};

	const std::string& logs = m_cfg.logs_dir.empty() ? m_cfg.top_dir : m_cfg.logs_dir;
	section(m_cfg.change_log, "the timeline: starts, games, settings, perf each minute, crashes, notes", 384 * 1024, 0);
	struct Session
	{
		const char* suffix;
		const char* what;
		size_t boot, emu, err;
	};
	const Session sessions[] = {
		{"", "this session", 512 * 1024, 2048 * 1024, 512 * 1024},
		{".1", "the session before; after a crash, the crashed one", 512 * 1024, 2048 * 1024, 512 * 1024},
		{".2", "two sessions back", 256 * 1024, 1024 * 1024, 256 * 1024},
	};
	for (const Session& ss : sessions)
	{
		section(logs + "/boot" + ss.suffix + ".log", ss.what, ss.boot, 64 * 1024);
		section(logs + "/emulog" + ss.suffix + ".txt", ss.what, ss.emu, 160 * 1024);
		section(logs + "/stderr" + ss.suffix + ".log", ss.what, ss.err, 32 * 1024);
	}
	section(logs + "/orbisvk-hang.txt", "the last GPU hang the driver caught", 64 * 1024, 32 * 1024);
	// vk-285-109: PCSX2's own dump of a GPU hang (GSDeviceVK.cpp), which settings.log points to; the reports
	// of Driv3r's hangs on vk-285-94 came without it.
	section(logs + "/vkhang.txt", "the last GPU hang PCSX2 caught", 64 * 1024, 32 * 1024);
	// vk-285-113: the hang before that one (PCSX2 renames its dump at each hang; the driver's note has a .1 too since the driver patch).
	// vk-285-112's Hitman hung five times in a row and only the last dump reached the report.
	section(logs + "/vkhang.1.txt", "the GPU hang before that, PCSX2's dump", 64 * 1024, 16 * 1024);
	section(logs + "/orbisvk-hang.1.txt", "the GPU hang before that, the driver's note", 64 * 1024, 16 * 1024);
	// vk-285-113: the hung session's own stderr.log and emulog.txt (GSDeviceVK.cpp OrbisKeepLogTail), which the three-session window above loses
	// when a tester plays on: vk-285-112's Zatch Bell hangs came in a report where two later sessions had pushed them out.
	section(logs + "/hang-stderr.txt", "stderr.log's end when the last GPU hang closed the app", 128 * 1024, 32 * 1024);
	section(logs + "/hang-emulog.txt", "emulog.txt's end when the last GPU hang closed the app", 128 * 1024, 32 * 1024);
	section(logs + "/hang-stderr.1.txt", "the same for the GPU hang before that", 64 * 1024, 16 * 1024);
	section(logs + "/hang-emulog.1.txt", "the same for the GPU hang before that", 64 * 1024, 16 * 1024);
	section(logs + "/pf.log", "page faults this session", 64 * 1024, 16 * 1024);

	// The settings, the switches and what is on the console.
	if (!m_cfg.top_dir.empty())
	{
		section(m_cfg.top_dir + "/gs.ini", "the settings every game starts from", 64 * 1024, 32 * 1024);
		section(m_cfg.top_dir + "/live.ini", "display and overlay switches", 16 * 1024, 8 * 1024);
		size_t total = 0;
		for (const std::string& n : ListNames(m_cfg.settings_dir))
		{
			if (total > 256 * 1024)
				break;
			if (n.size() < 5 || n.compare(n.size() - 4, 4, ".ini") != 0)
				continue; // not the .before-recommended copies
			const size_t before = out.size();
			section(m_cfg.settings_dir + "/" + n, "a game's own settings", 32 * 1024, 16 * 1024);
			total += out.size() - before;
		}
		auto names = [&](const std::string& dir, const char* what) {
			const std::vector<std::string> list = ListNames(dir);
			out += "\n===== " + std::string(what) + ": " + std::to_string(list.size()) + " =====\n";
			for (const std::string& n : list)
				out += n + "\n";
		};
		names(m_cfg.top_dir + "/flags", "switch files in flags/");
		names(m_cfg.patches_dir, "patch files");
		names(m_cfg.top_dir + "/cheats", "cheat files");
	}
	{
		const std::vector<GameInfo> games = Games();
		out += "\n===== games: " + std::to_string(games.size()) + " (file | serial | size | folder) =====\n";
		for (const GameInfo& g : games)
			out += g.file + " | " + (g.serial.empty() ? std::string("no serial") : g.serial) + " | " +
			       std::to_string(static_cast<unsigned long long>(g.bytes)) + " | " + g.path.substr(0, g.path.rfind('/')) + "\n";
	}
	out += "\n===== end of the report =====\n";

	// The file's name: the build and the console's time, e.g. Caliza-test1-2026-09-27_1403.txt.
	std::string when = Stamp(); // "2026-09-27 14:03:22"
	when = when.substr(0, 10) + "_" + when.substr(11, 2) + when.substr(14, 2);
	char name[96];
	if (m_cfg.test_build > 0)
		std::snprintf(name, sizeof(name), "Caliza-test%d-%s.txt", m_cfg.test_build, when.c_str());
	else
		std::snprintf(name, sizeof(name), "Caliza-logs-%s.txt", when.c_str());
	res.type = "text/plain; charset=utf-8";
	res.disposition = std::string("attachment; filename=\"") + name + "\"";
	res.send_timeout_s = 60;
	std::printf("[web] logs report: %zu bytes in %.0f ms\n", out.size(), (Now() - t0) * 1000.0);
	std::fflush(stdout);
	if (req.method == "GET")
		Log(req, "logs downloaded (" + Human(static_cast<long long>(out.size())) + ")");
	res.body = std::move(out);
}

// Test build 1 (vk-285-55): a tester's own words about what happened, on one line of the settings
// log, beside the app's own lines from the same moment.
// vk-285-139 (AI-assisted; swordpdf: "multi-disc and disc-change support (to even support gameshark iso)"): while a game runs,
// the page's Disc row lists the game's discs, then every image on the shelf, and puts the one picked in.
void WebServer::ApiDiscs(Response& res)
{
	const std::string current = m_cfg.current_disc ? m_cfg.current_disc() : std::string();
	const std::vector<std::string> set = m_cfg.disc_set ? m_cfg.disc_set() : std::vector<std::string>();
	auto name_of = [](const std::string& p) { return p.substr(p.rfind('/') + 1); };
	std::string out = "{\"current\":" + Json(current) + ",\"set\":[";
	for (size_t i = 0; i < set.size(); i++)
		out += std::string(i ? "," : "") + "{\"path\":" + Json(set[i]) + ",\"name\":" + Json(name_of(set[i])) + "}";
	out += "],\"games\":[";
	bool first = true;
	for (const GameInfo& g : Games())
	{
		if (IsElfName(g.file.c_str()))
			continue;
		out += std::string(first ? "" : ",") + "{\"path\":" + Json(g.path) + ",\"title\":" + Json(g.title) + "}";
		first = false;
	}
	res.body = out + "]}";
}

void WebServer::ApiDisc(const Request& req, Response& res)
{
	const std::string path = Trim(req.body);
	bool known = false;
	if (m_cfg.disc_set)
		for (const std::string& p : m_cfg.disc_set())
			known = known || p == path;
	for (const GameInfo& g : Games())
		known = known || (g.path == path && !IsElfName(g.file.c_str()));
	if (path.empty() || !known)
	{
		res.status = 400;
		res.body = Error("not one of the console's disc images");
		return;
	}
	if (!m_cfg.change_disc || !m_cfg.change_disc(path))
	{
		res.status = 409;
		res.body = Error("no game is running");
		return;
	}
	if (!m_cfg.change_log.empty())
		AppendSettingsLog(m_cfg.change_log, "page: change disc to " + path);
	res.body = "{\"ok\":true}";
}

void WebServer::ApiNote(const Request& req, Response& res)
{
	std::string text;
	for (const char c : req.body)
	{
		if (c == '\r')
			continue;
		if (c == '\n' || c == '\t')
			text += (c == '\n' && !text.empty() && text.back() != ' ') ? " / " : " ";
		else if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f)
			text += c;
	}
	text = Trim(text);
	if (text.size() > 1500)
	{
		size_t cut = 1500;
		while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) // not inside a UTF-8 character
			cut--;
		text.resize(cut);
	}
	if (text.empty())
	{
		res.status = 400;
		res.body = Error("empty note");
		return;
	}
	Log(req, "tester note: " + text);
	std::printf("[note] %s\n", text.c_str());
	std::fflush(stdout);
	res.body = "{\"ok\":true}";
}

// vk-285-113: the memory cards the slots can hold: {"cards":[{"name","bytes"}],"sizes":[8,16,32,64],"defaults":[...]}.
void WebServer::ApiMemcards(Response& res)
{
	res.body = CardsJson(m_cfg.memcards_dir, std::string());
}

// vk-285-113: the body is "create <MB> <name>": a blank PS2 card of 8, 16, 32 or 64 MB, made beside its final name and
// renamed, so a card that failed half way (a full disk) is never left for PCSX2 to find. ".ps2" is added to a name
// without it. The card is unformatted: the game or the PS2 browser formats it, as with any new card.
void WebServer::ApiMemcardCreate(const Request& req, Response& res)
{
	if (m_cfg.memcards_dir.empty())
	{
		res.status = 404;
		res.body = Error("no memory cards folder");
		return;
	}
	const std::string body = Trim(req.body);
	const size_t s1 = body.find(' ');
	const size_t s2 = s1 == std::string::npos ? s1 : body.find(' ', s1 + 1);
	if (s2 == std::string::npos || body.compare(0, s1, "create") != 0)
	{
		res.status = 400;
		res.body = Error("expected: create <MB> <name>");
		return;
	}
	const std::string mb_text = body.substr(s1 + 1, s2 - s1 - 1);
	std::string name = Trim(body.substr(s2 + 1));
	if (mb_text != "8" && mb_text != "16" && mb_text != "32" && mb_text != "64")
	{
		res.status = 400;
		res.body = Error("a card is 8, 16, 32 or 64 MB");
		return;
	}
	const uint64_t mb = std::strtoull(mb_text.c_str(), nullptr, 10);
	if (name.size() < 4 || Lower(name.substr(name.size() - 4)) != ".ps2")
		name += ".ps2";
	else
		name = name.substr(0, name.size() - 4) + ".ps2"; // ".PS2" too, as the core lists lower case only
	if (!NewCardNameOk(name))
	{
		res.status = 400;
		res.body = Error("use letters, digits, spaces and - _ . ( ) in the name");
		return;
	}
	size_t count = 0;
	bool taken = false;
	if (DIR* d = opendir(m_cfg.memcards_dir.c_str()))
	{
		while (dirent* e = readdir(d))
		{
			const std::string other = e->d_name;
			count++;
			taken = taken || Lower(other) == Lower(name); // a name that differs in case is confusing too
		}
		closedir(d);
	}
	else if (mkdir(m_cfg.memcards_dir.c_str(), 0777) != 0 && errno != EEXIST)
	{
		res.status = 500;
		res.body = Error("could not make the memory cards folder");
		return;
	}
	if (taken)
	{
		res.status = 409;
		res.body = Error(("a card called " + name + " is there already").c_str());
		return;
	}
	if (count > 400)
	{
		res.status = 400;
		res.body = Error("too many files in the memory cards folder");
		return;
	}
	const std::string final_path = m_cfg.memcards_dir + "/" + name, tmp_path = m_cfg.memcards_dir + "/." + name + ".tmp";
	FILE* f = std::fopen(tmp_path.c_str(), "wb");
	if (!f)
	{
		std::printf("[web] memory card %s: could not create the file (errno %d)\n", name.c_str(), errno);
		std::fflush(stdout);
		res.status = 500;
		res.body = Error("could not create the file");
		return;
	}
	const std::vector<unsigned char> block(static_cast<size_t>(kCardMb / 2), 0xFF); // 1024 * 528 bytes: a page run, 2 to the MB
	uint64_t left = mb * kCardMb;
	bool ok = true;
	while (ok && left > 0)
	{
		const size_t n = static_cast<size_t>(std::min<uint64_t>(left, block.size()));
		ok = std::fwrite(block.data(), 1, n, f) == n;
		left -= n;
	}
	ok = std::fflush(f) == 0 && ok;
	ok = std::fclose(f) == 0 && ok;
	if (ok && std::rename(tmp_path.c_str(), final_path.c_str()) != 0)
		ok = false;
	if (!ok)
	{
		const int err = errno;
		unlink(tmp_path.c_str());
		std::printf("[web] memory card %s (%llu MB): writing failed (errno %d)\n", name.c_str(), static_cast<unsigned long long>(mb), err);
		std::fflush(stdout);
		res.status = 507;
		res.body = Error("the card could not be written: is the disk full?");
		return;
	}
	std::printf("[web] memory card %s made: %llu MB\n", name.c_str(), static_cast<unsigned long long>(mb));
	std::fflush(stdout);
	Log(req, "memory card made: " + name + " (" + mb_text + " MB, blank)");
	res.body = CardsJson(m_cfg.memcards_dir, name);
}

void WebServer::Log(const Request& req, const std::string& what)
{
	std::string playing;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		playing = m_now_playing;
	}
	AppendSettingsLog(m_cfg.change_log, "web " + (req.peer.empty() ? std::string("?") : req.peer) + ": " + what +
	                                        (playing.empty() ? std::string(" [on the shelf]") : " [playing " + playing + "]"));
}
} // namespace fe
