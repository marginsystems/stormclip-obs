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

#include "clean-video.hpp"

#include <cctype>
#include <cstring>

namespace stormclip {

namespace {

bool isJsonWs(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool isAsciiDigit(char c)
{
	return c >= '0' && c <= '9';
}

void skipWs(const std::string &s, size_t &pos)
{
	while (pos < s.size() && isJsonWs(s[pos]))
		++pos;
}

bool skipString(const std::string &s, size_t &pos, std::string *out = nullptr)
{
	if (pos >= s.size() || s[pos] != '"')
		return false;
	++pos;
	std::string tmp;
	while (pos < s.size()) {
		const unsigned char uc = static_cast<unsigned char>(s[pos++]);
		if (uc == '"') {
			if (out)
				*out = std::move(tmp);
			return true;
		}
		if (uc < 0x20)
			return false;
		if (uc == '\\') {
			if (pos >= s.size())
				return false;
			const char esc = s[pos++];
			switch (esc) {
			case '"':
				tmp.push_back('"');
				break;
			case '\\':
				tmp.push_back('\\');
				break;
			case '/':
				tmp.push_back('/');
				break;
			case 'b':
				tmp.push_back('\b');
				break;
			case 'f':
				tmp.push_back('\f');
				break;
			case 'n':
				tmp.push_back('\n');
				break;
			case 'r':
				tmp.push_back('\r');
				break;
			case 't':
				tmp.push_back('\t');
				break;
			case 'u': {
				if (pos + 4 > s.size())
					return false;
				unsigned int code = 0;
				for (int i = 0; i < 4; ++i) {
					const unsigned char h = static_cast<unsigned char>(s[pos++]);
					if (h >= '0' && h <= '9')
						code = (code << 4) | (h - '0');
					else if (h >= 'a' && h <= 'f')
						code = (code << 4) | (h - 'a' + 10);
					else if (h >= 'A' && h <= 'F')
						code = (code << 4) | (h - 'A' + 10);
					else
						return false;
				}
				if (code < 0x80) {
					tmp.push_back(static_cast<char>(code));
				} else if (code < 0x800) {
					tmp.push_back(static_cast<char>(0xC0 | (code >> 6)));
					tmp.push_back(static_cast<char>(0x80 | (code & 0x3F)));
				} else {
					tmp.push_back(static_cast<char>(0xE0 | (code >> 12)));
					tmp.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
					tmp.push_back(static_cast<char>(0x80 | (code & 0x3F)));
				}
				break;
			}
			default:
				return false;
			}
		} else {
			tmp.push_back(static_cast<char>(uc));
		}
	}
	return false;
}

bool skipValue(const std::string &s, size_t &pos, int depth)
{
	if (depth > 8)
		return false;
	skipWs(s, pos);
	if (pos >= s.size())
		return false;
	const char c = s[pos];
	if (c == '"')
		return skipString(s, pos);
	if (c == '{' || c == '[') {
		const char close = c == '{' ? '}' : ']';
		++pos;
		skipWs(s, pos);
		if (pos < s.size() && s[pos] == close) {
			++pos;
			return true;
		}
		while (pos < s.size()) {
			if (c == '{') {
				if (!skipString(s, pos))
					return false;
				skipWs(s, pos);
				if (pos >= s.size() || s[pos] != ':')
					return false;
				++pos;
			}
			if (!skipValue(s, pos, depth + 1))
				return false;
			skipWs(s, pos);
			if (pos >= s.size())
				return false;
			if (s[pos] == close) {
				++pos;
				return true;
			}
			if (s[pos] != ',')
				return false;
			++pos;
			skipWs(s, pos);
		}
		return false;
	}
	if (s.compare(pos, 4, "true") == 0) {
		pos += 4;
		return true;
	}
	if (s.compare(pos, 5, "false") == 0) {
		pos += 5;
		return true;
	}
	if (s.compare(pos, 4, "null") == 0) {
		pos += 4;
		return true;
	}
	if (s[pos] == '-')
		++pos;
	if (pos >= s.size() || !isAsciiDigit(s[pos]))
		return false;
	if (s[pos] == '0') {
		++pos;
	} else {
		while (pos < s.size() && isAsciiDigit(s[pos]))
			++pos;
	}
	if (pos < s.size() && s[pos] == '.') {
		++pos;
		if (pos >= s.size() || !isAsciiDigit(s[pos]))
			return false;
		while (pos < s.size() && isAsciiDigit(s[pos]))
			++pos;
	}
	if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
		++pos;
		if (pos < s.size() && (s[pos] == '+' || s[pos] == '-'))
			++pos;
		if (pos >= s.size() || !isAsciiDigit(s[pos]))
			return false;
		while (pos < s.size() && isAsciiDigit(s[pos]))
			++pos;
	}
	return true;
}

} // namespace

CleanVideoBitratePlan cleanVideoBitratePlan(bool enabled)
{
	if (!enabled)
		return {kTotalVideoBudgetKbps, 0};
	return {kCleanVideoMainKbps, kCleanFacecamKbps};
}

std::string pickCleanFacecamSourceName(const ResolvedSceneLayout &layout)
{
	for (const ResolvedSourceInfo &src : layout.sources) {
		if (src.effectiveRole == VideoSourceRole::Cam && !src.occluded && !src.name.empty())
			return src.name;
	}
	return {};
}

bool shouldAttachCleanFacecamTrack(bool enabled, bool onStormClipProfile, const std::string &restreamKeyId,
				   const std::string &camSourceName)
{
	return enabled && onStormClipProfile && !restreamKeyId.empty() && !camSourceName.empty();
}

CleanVideoBitratePlan streamVideoBitratePlan(bool enabled, bool onStormClipProfile, const std::string &restreamKeyId,
					     const std::string &visibleCamSourceName)
{
	return cleanVideoBitratePlan(
		shouldAttachCleanFacecamTrack(enabled, onStormClipProfile, restreamKeyId, visibleCamSourceName));
}

bool shouldDetachStaleCleanVideoTrack(bool attached, bool streamingStarting, bool frontendStreamingActive,
				      bool outputActive)
{
	return attached && !streamingStarting && !frontendStreamingActive && !outputActive;
}

bool shouldAttachCleanScreen(bool enabled, bool facecamAttached, const std::string &restreamKeyId,
			     const std::string &server)
{
	if (!enabled || !facecamAttached || restreamKeyId.empty())
		return false;
	// Match the complete endpoint, not a substring of an arbitrary custom destination.
	for (const char *host : {"nyc.clipswarm.ai", "sgp.clipswarm.ai", "ingest.clipswarm.ai"}) {
		for (const char *scheme : {"rtmp://", "rtmps://"}) {
			const std::string url = std::string(scheme) + host + "/live";
			if (server == url || server == url + "/")
				return true;
		}
	}
	return false;
}

bool parseCleanVideoConfig(const std::string &json)
{
	size_t pos = 0;
	skipWs(json, pos);
	if (pos >= json.size() || json[pos] != '{')
		return false;
	++pos;
	skipWs(json, pos);
	if (pos < json.size() && json[pos] == '}') {
		++pos;
		skipWs(json, pos);
		return false;
	}
	bool enabled = false;
	while (pos < json.size()) {
		skipWs(json, pos);
		std::string key;
		if (!skipString(json, pos, &key))
			return false;
		skipWs(json, pos);
		if (pos >= json.size() || json[pos] != ':')
			return false;
		++pos;
		skipWs(json, pos);
		if (key == "enabled") {
			if (json.compare(pos, 4, "true") == 0) {
				enabled = true;
				pos += 4;
			} else if (json.compare(pos, 5, "false") == 0) {
				enabled = false;
				pos += 5;
			} else {
				return false;
			}
		} else if (!skipValue(json, pos, 0)) {
			return false;
		}
		skipWs(json, pos);
		if (pos < json.size() && json[pos] == ',') {
			++pos;
			continue;
		}
		if (pos < json.size() && json[pos] == '}') {
			++pos;
			skipWs(json, pos);
			return pos == json.size() ? enabled : false;
		}
		return false;
	}
	return false;
}

std::string serializeCleanVideoConfig(bool enabled)
{
	return enabled ? "{\"enabled\":true}" : "{\"enabled\":false}";
}

} // namespace stormclip
