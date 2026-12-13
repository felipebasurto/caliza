// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+
#pragma once

#include <string>
#include <string_view>

// The scanner, disc-type probe, achievement reader and VM must agree on
// which executable owns the patches, save data and settings for this disc.
namespace DiscIdentity
{
inline char Upper(char c)
{
	return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
}

inline bool Equals(std::string_view text, std::string_view upper)
{
	if (text.size() != upper.size())
		return false;
	for (size_t i = 0; i < text.size(); i++)
		if (Upper(text[i]) != upper[i])
			return false;
	return true;
}

inline std::string_view Trim(std::string_view text)
{
	const size_t first = text.find_first_not_of(" \t\r");
	if (first == std::string_view::npos)
		return {};
	return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

inline bool IsSystemCnf(std::string_view name)
{
	return Equals(name.substr(0, name.find(';')), "SYSTEM.CNF");
}

struct BootInfo
{
	bool ps2 = false;
	std::string executable;
	std::string version;
	std::string video_mode;
};

inline BootInfo Parse(std::string_view cnf)
{
	BootInfo result;
	if (cnf.substr(0, 3) == "\xef\xbb\xbf")
		cnf.remove_prefix(3);
	cnf = cnf.substr(0, cnf.find('\0'));
	while (!cnf.empty())
	{
		const size_t end = cnf.find_first_of("\r\n");
		const std::string_view line = cnf.substr(0, end);
		cnf.remove_prefix(end == std::string_view::npos ? cnf.size() : end + 1);
		const size_t eq = line.find('=');
		if (eq == std::string_view::npos)
			continue;
		const auto key = Trim(line.substr(0, eq));
		auto value = Trim(line.substr(eq + 1));
		if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
			value = value.substr(1, value.size() - 2);
		if (value.empty())
			continue;
		const bool ps2 = Equals(key, "BOOT2");
		if (ps2 || (!result.ps2 && Equals(key, "BOOT")))
		{
			result.ps2 = ps2;
			result.executable = value;
			// cdvdLoadDiscElf expects a lowercase device name. Keep the path
			// itself intact, including any subdirectory and ISO version.
			if (Equals(value.substr(0, 7), "CDROM0:") || Equals(value.substr(0, 6), "CDROM:"))
				result.executable.replace(0, 5, "cdrom");
		}
		else if (Equals(key, "VER"))
			result.version = value;
		else if (Equals(key, "VMODE"))
			result.video_mode = value;
	}
	return result;
}

inline std::string Serial(std::string_view executable)
{
	executable = Trim(executable.substr(0, executable.find(';')));
	const size_t slash = executable.find_last_of(":/\\");
	if (slash != std::string_view::npos)
		executable.remove_prefix(slash + 1);

	// Most discs use SLUS_123.45. Also keep reissue suffixes (e.g.
	// SLUS_217.82B) and the shorter product codes in GameIndex.
	const size_t sep = executable.find_first_of("_-");
	if ((sep != 3 && sep != 4) || executable.size() > 13)
		return {};
	std::string serial;
	bool digit = false;
	for (size_t i = 0; i < executable.size(); ++i)
	{
		const char c = Upper(executable[i]);
		if (i == sep)
			serial += '-';
		else if (i == sep + 4 && c == '.')
			continue;
		else if (c >= 'A' && c <= 'Z')
			serial += c;
		else if (c >= '0' && c <= '9')
		{
			digit |= i > sep;
			serial += c;
		}
		else
			return {};
	}
	const size_t suffix = serial.size() - sep - 1;
	return digit && suffix >= 4 && suffix <= 7 ? serial : std::string();
}

inline std::string PS2Serial(std::string_view cnf)
{
	const BootInfo info = Parse(cnf);
	return info.ps2 ? Serial(info.executable) : std::string();
}
} // namespace DiscIdentity
