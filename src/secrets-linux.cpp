/*
StormClip for OBS Studio
Copyright (C) 2026 Mergestorm, Inc. <contact@mergestorm.ai>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "secrets.hpp"

#include <obs-module.h>
#include <util/platform.h>

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace stormclip {

namespace {

constexpr const char *kSecretFile = "api-key";

std::string secretPath()
{
	char *p = obs_module_config_path(kSecretFile);
	std::string out = p ? p : "";
	bfree(p);
	return out;
}

} // namespace

std::string loadApiKey()
{
	const std::string path = secretPath();
	if (path.empty())
		return {};
	const int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return {};
	std::string out;
	char buf[512];
	ssize_t n = 0;
	while ((n = read(fd, buf, sizeof(buf))) > 0 && out.size() < 1024)
		out.append(buf, static_cast<size_t>(n));
	close(fd);
	while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
		out.pop_back();
	return out;
}

bool saveApiKey(const std::string &apiKey)
{
	if (apiKey.empty())
		return clearApiKey();
	char *folder = obs_module_config_path("");
	if (folder) {
		os_mkdirs(folder);
		chmod(folder, 0700);
		bfree(folder);
	}
	const std::string path = secretPath();
	if (path.empty())
		return false;
	const std::string tmp = path + ".tmp";
	const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return false;
	fchmod(fd, 0600);
	size_t written = 0;
	while (written < apiKey.size()) {
		const ssize_t n = write(fd, apiKey.data() + written, apiKey.size() - written);
		if (n <= 0) {
			close(fd);
			unlink(tmp.c_str());
			return false;
		}
		written += static_cast<size_t>(n);
	}
	const bool syncOk = fsync(fd) == 0;
	const bool closeOk = close(fd) == 0;
	if (!syncOk || !closeOk) {
		unlink(tmp.c_str());
		return false;
	}
	if (rename(tmp.c_str(), path.c_str()) != 0) {
		unlink(tmp.c_str());
		return false;
	}
	return true;
}

bool clearApiKey()
{
	const std::string path = secretPath();
	if (path.empty())
		return true;
	return unlink(path.c_str()) == 0 || errno == ENOENT;
}

} // namespace stormclip
