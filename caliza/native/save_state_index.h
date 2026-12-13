// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../core/contract.h"

#include <ctime>
#include <dirent.h>
#include <map>
#include <set>
#include <string>
#include <sys/stat.h>

namespace caliza
{
// The library groups several discs into a single row; the VM writes states
// under the serial and CRC of the image actually in the drive.
class SaveStateIndex
{
	struct Summary
	{
		std::string autosave;
		std::time_t modified = 0;
		uint32_t count = 0;
	};
	std::map<std::string, Summary> m_states;

public:
	void Scan(const std::string& directory)
	{
		m_states.clear();
		DIR* dir = opendir(directory.c_str());
		if (!dir)
			return;
		while (const auto* entry = readdir(dir))
		{
			const std::string name = entry->d_name;
			const size_t split = name.find(" (");
			if (!split || split == std::string::npos || name.size() < split + 15 ||
				name[split + 10] != ')' || name.find_first_not_of("0123456789abcdefABCDEF", split + 2) != split + 10)
				continue;
			const std::string suffix = name.substr(split + 11);
			const bool resume = suffix == ".resume.p2s" || suffix == ".resume.p2s.backup";
			if (!resume && (suffix.size() != 7 || suffix.front() != '.' || suffix.substr(3) != ".p2s" ||
				suffix.find_first_not_of("0123456789", 1) != 3))
				continue;
			Summary& summary = m_states[name.substr(0, split)];
			if (!resume)
			{
				++summary.count;
				continue;
			}
			const std::string full = directory + "/" + name;
			struct stat st = {};
			if (stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
				continue;
			if (suffix == ".resume.p2s.backup")
			{
				struct stat primary = {};
				if (stat(full.substr(0, full.size() - 7).c_str(), &primary) == 0 && S_ISREG(primary.st_mode) && primary.st_size > 0)
					continue;
			}
			++summary.count;
			if (summary.autosave.empty() || st.st_mtime > summary.modified ||
				(st.st_mtime == summary.modified && full < summary.autosave))
			{
				summary.autosave = full;
				summary.modified = st.st_mtime;
			}
		}
		closedir(dir);
	}

	template <typename ReadSerial>
	void Project(GameEntry& game, ReadSerial read_serial) const
	{
		game.save_state_count = 0;
		game.autosave_path.clear();
		game.autosave_disc_path.clear();
		if (m_states.empty())
			return;
		std::time_t latest = 0;
		const auto add = [&](const std::string& serial, const std::string& path) {
			const auto it = m_states.find(serial);
			if (it == m_states.end())
				return;
			const Summary& ss = it->second;
			game.save_state_count += ss.count;
			if (!ss.autosave.empty() && (game.autosave_path.empty() || ss.modified > latest))
			{
				latest = ss.modified;
				game.autosave_path = ss.autosave;
				game.autosave_disc_path = path;
			}
		};
		add(game.serial, game.path);
		if (game.disc_paths.size() < 2)
			return;
		std::set<std::string> seen{game.serial};
		for (const auto& path : game.disc_paths)
		{
			if (path == game.path)
				continue;
			const std::string serial = read_serial(path);
			if (!serial.empty() && seen.insert(serial).second)
				add(serial, path);
		}
	}
};
} // namespace caliza
