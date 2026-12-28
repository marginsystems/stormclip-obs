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

#include "scene-layout.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace stormclip {
namespace {

double clamp01(double v)
{
	return std::max(0.0, std::min(1.0, v));
}

double round4(double v)
{
	return std::round(v * 10000.0) / 10000.0;
}

std::string toLowerAscii(const std::string &s)
{
	std::string out;
	out.reserve(s.size());
	for (unsigned char c : s)
		out.push_back(static_cast<char>(std::tolower(c)));
	return out;
}

bool containsAny(const std::string &haystackLower, std::initializer_list<const char *> needles)
{
	for (const char *n : needles) {
		if (haystackLower.find(n) != std::string::npos)
			return true;
	}
	return false;
}

bool isKnownCameraId(const std::string &id)
{
	static const std::unordered_set<std::string> kIds = {
		"av_capture_input", "av_capture_input_v2", "macos-avcapture", "macos-avcapture-fast",
		"dshow_input",      "v4l2_input",          "droidcam_obs",    "iriun_source",
		"camo_source",      "obs_camera_source",
	};
	return kIds.count(id) > 0;
}

bool isKnownScreenId(const std::string &id)
{
	static const std::unordered_set<std::string> kIds = {
		"game_capture",
		"window_capture",
		"monitor_capture",
		"display_capture",
		"screen_capture",
		"sck_video_capture",
		"syphon-input",
		"xcomposite_input",
		"xshm_input",
		"pipewire-desktop-capture-source",
		"pipewire-window-capture-source",
		"decklink-input",
		"spout_capture",
	};
	return kIds.count(id) > 0;
}

bool isVtuberOrCamCandidateId(const std::string &id)
{
	return id == "window_capture" || id == "spout_capture" || id == "syphon-input" || id == "browser_source" ||
	       id == "ndi_source" || id == "obs-ndi-source";
}

bool isLikelyCaptureCardName(const std::string &nameLower)
{
	return containsAny(nameLower, {"hd60", "4k60", "elgato 4k", "capture card", "avermedia", "ps5", "ps4", "xbox",
				       "switch", "nintendo", "gameplay", "console", "hdmi"});
}

bool isLikelyCameraName(const std::string &nameLower)
{
	return containsAny(nameLower, {"webcam", "facecam", "camera", "vtube", "vseeface", "vdo.ninja", "camo",
				       "iphone cam", "continuity"});
}

struct Bounds2D {
	double minX = 0.0;
	double minY = 0.0;
	double maxX = 0.0;
	double maxY = 0.0;
};

Bounds2D transformRectBounds(const Mat4 &m, double w, double h)
{
	const double corners[4][2] = {{0.0, 0.0}, {w, 0.0}, {0.0, h}, {w, h}};
	Bounds2D b;
	bool first = true;
	for (const auto &c : corners) {
		// Row-vector multiplication matching libobs `vec4_transform`: out = [x, y, 0, 1] * m.
		const double ox = c[0] * m.m[0][0] + c[1] * m.m[1][0] + m.m[3][0];
		const double oy = c[0] * m.m[0][1] + c[1] * m.m[1][1] + m.m[3][1];
		if (first) {
			b.minX = b.maxX = ox;
			b.minY = b.maxY = oy;
			first = false;
		} else {
			b.minX = std::min(b.minX, ox);
			b.maxX = std::max(b.maxX, ox);
			b.minY = std::min(b.minY, oy);
			b.maxY = std::max(b.maxY, oy);
		}
	}
	return b;
}

double overlapShare(const RectF &inner, const RectF &cover)
{
	const double ix0 = std::max(inner.x, cover.x);
	const double iy0 = std::max(inner.y, cover.y);
	const double ix1 = std::min(inner.x + inner.w, cover.x + cover.w);
	const double iy1 = std::min(inner.y + inner.h, cover.y + cover.h);
	if (ix1 <= ix0 || iy1 <= iy0)
		return 0.0;
	const double innerArea = inner.area();
	if (innerArea <= 0.0)
		return 0.0;
	return ((ix1 - ix0) * (iy1 - iy0)) / innerArea;
}

std::string jsonEscape(const std::string &s)
{
	std::string out;
	out.reserve(s.size() + 8);
	for (unsigned char c : s) {
		switch (c) {
		case '"':
			out += "\\\"";
			break;
		case '\\':
			out += "\\\\";
			break;
		case '\b':
			out += "\\b";
			break;
		case '\f':
			out += "\\f";
			break;
		case '\n':
			out += "\\n";
			break;
		case '\r':
			out += "\\r";
			break;
		case '\t':
			out += "\\t";
			break;
		default:
			if (c < 0x20) {
				char buf[8];
				std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
				out += buf;
			} else {
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	return out;
}

std::string formatNumber4(double v)
{
	// Locale-independent 4-decimal formatting so decimal-comma locales never emit invalid JSON.
	const long long scaled = std::llround(v * 10000.0);
	if (scaled == 0)
		return "0";
	const bool neg = scaled < 0;
	const unsigned long long absScaled = neg ? static_cast<unsigned long long>(-(scaled + 1)) + 1ULL
						 : static_cast<unsigned long long>(scaled);
	const unsigned long long whole = absScaled / 10000ULL;
	unsigned long long frac = absScaled % 10000ULL;
	std::string out;
	if (neg)
		out.push_back('-');
	out += std::to_string(whole);
	if (frac == 0)
		return out;
	char fracBuf[5];
	fracBuf[0] = static_cast<char>('0' + (frac / 1000ULL) % 10ULL);
	fracBuf[1] = static_cast<char>('0' + (frac / 100ULL) % 10ULL);
	fracBuf[2] = static_cast<char>('0' + (frac / 10ULL) % 10ULL);
	fracBuf[3] = static_cast<char>('0' + frac % 10ULL);
	fracBuf[4] = '\0';
	int len = 4;
	while (len > 0 && fracBuf[len - 1] == '0')
		--len;
	out.push_back('.');
	out.append(fracBuf, static_cast<size_t>(len));
	return out;
}

std::string formatRectJson(const RectF &r)
{
	return "{\"x\":" + formatNumber4(r.x) + ",\"y\":" + formatNumber4(r.y) + ",\"w\":" + formatNumber4(r.w) +
	       ",\"h\":" + formatNumber4(r.h) + "}";
}

bool parseJsonString(const std::string &s, size_t &pos, std::string &out)
{
	if (pos >= s.size() || s[pos] != '"')
		return false;
	++pos;
	out.clear();
	while (pos < s.size()) {
		char c = s[pos++];
		if (c == '"')
			return true;
		if (c == '\\') {
			if (pos >= s.size())
				return false;
			char esc = s[pos++];
			switch (esc) {
			case '"':
			case '\\':
			case '/':
				out.push_back(esc);
				break;
			case 'b':
				out.push_back('\b');
				break;
			case 'f':
				out.push_back('\f');
				break;
			case 'n':
				out.push_back('\n');
				break;
			case 'r':
				out.push_back('\r');
				break;
			case 't':
				out.push_back('\t');
				break;
			case 'u': {
				auto parseHex4 = [&](unsigned int &unit) -> bool {
					if (pos + 4 > s.size())
						return false;
					unit = 0;
					for (int i = 0; i < 4; ++i) {
						char h = s[pos++];
						unit <<= 4;
						if (h >= '0' && h <= '9')
							unit |= static_cast<unsigned int>(h - '0');
						else if (h >= 'a' && h <= 'f')
							unit |= static_cast<unsigned int>(h - 'a' + 10);
						else if (h >= 'A' && h <= 'F')
							unit |= static_cast<unsigned int>(h - 'A' + 10);
						else
							return false;
					}
					return true;
				};
				unsigned int unit1 = 0;
				if (!parseHex4(unit1))
					return false;
				unsigned int code = unit1;
				if (unit1 >= 0xD800 && unit1 <= 0xDBFF) {
					if (pos + 2 > s.size() || s[pos] != '\\' || s[pos + 1] != 'u')
						return false;
					pos += 2;
					unsigned int unit2 = 0;
					if (!parseHex4(unit2) || unit2 < 0xDC00 || unit2 > 0xDFFF)
						return false;
					code = 0x10000u + ((unit1 - 0xD800u) << 10) + (unit2 - 0xDC00u);
				} else if (unit1 >= 0xDC00 && unit1 <= 0xDFFF) {
					return false;
				}
				if (code < 0x80) {
					out.push_back(static_cast<char>(code));
				} else if (code < 0x800) {
					out.push_back(static_cast<char>(0xC0 | (code >> 6)));
					out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
				} else if (code < 0x10000) {
					out.push_back(static_cast<char>(0xE0 | (code >> 12)));
					out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
					out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
				} else {
					out.push_back(static_cast<char>(0xF0 | (code >> 18)));
					out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
					out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
					out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
				}
				break;
			}
			default:
				return false;
			}
		} else {
			out.push_back(c);
		}
	}
	return false;
}

void skipWs(const std::string &s, size_t &pos)
{
	while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos])))
		++pos;
}

bool skipJsonValue(const std::string &s, size_t &pos, int depth = 0)
{
	if (depth > 16)
		return false;
	skipWs(s, pos);
	if (pos >= s.size())
		return false;
	const char c = s[pos];
	if (c == '"') {
		std::string ignored;
		return parseJsonString(s, pos, ignored);
	}
	if (c == '{') {
		++pos;
		skipWs(s, pos);
		if (pos < s.size() && s[pos] == '}') {
			++pos;
			return true;
		}
		while (pos < s.size()) {
			std::string k;
			if (!parseJsonString(s, pos, k))
				return false;
			skipWs(s, pos);
			if (pos >= s.size() || s[pos] != ':')
				return false;
			++pos;
			if (!skipJsonValue(s, pos, depth + 1))
				return false;
			skipWs(s, pos);
			if (pos < s.size() && s[pos] == ',') {
				++pos;
				skipWs(s, pos);
				continue;
			}
			if (pos < s.size() && s[pos] == '}') {
				++pos;
				return true;
			}
			return false;
		}
		return false;
	}
	if (c == '[') {
		++pos;
		skipWs(s, pos);
		if (pos < s.size() && s[pos] == ']') {
			++pos;
			return true;
		}
		while (pos < s.size()) {
			if (!skipJsonValue(s, pos, depth + 1))
				return false;
			skipWs(s, pos);
			if (pos < s.size() && s[pos] == ',') {
				++pos;
				continue;
			}
			if (pos < s.size() && s[pos] == ']') {
				++pos;
				return true;
			}
			return false;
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
	if (c == '-' || (c >= '0' && c <= '9')) {
		++pos;
		while (pos < s.size() && (std::isdigit(static_cast<unsigned char>(s[pos])) || s[pos] == '.' ||
					  s[pos] == 'e' || s[pos] == 'E' || s[pos] == '+' || s[pos] == '-')) {
			++pos;
		}
		return true;
	}
	return false;
}

} // namespace

Mat4 multiplyMat4(const Mat4 &child, const Mat4 &parent)
{
	Mat4 out;
	for (int r = 0; r < 4; ++r) {
		for (int c = 0; c < 4; ++c) {
			float sum = 0.0f;
			for (int k = 0; k < 4; ++k)
				sum += child.m[r][k] * parent.m[k][c];
			out.m[r][c] = sum;
		}
	}
	return out;
}

std::optional<RectF> computeItemCanvasRect(const Mat4 &drawTransform, double croppedWidth, double croppedHeight,
					   const std::optional<Mat4> &clipBoxTransform, int canvasWidth,
					   int canvasHeight)
{
	if (canvasWidth <= 0 || canvasHeight <= 0 || croppedWidth <= 0.0 || croppedHeight <= 0.0)
		return std::nullopt;

	Bounds2D b = transformRectBounds(drawTransform, croppedWidth, croppedHeight);
	if (clipBoxTransform.has_value()) {
		const Bounds2D clip = transformRectBounds(*clipBoxTransform, 1.0, 1.0);
		b.minX = std::max(b.minX, clip.minX);
		b.minY = std::max(b.minY, clip.minY);
		b.maxX = std::min(b.maxX, clip.maxX);
		b.maxY = std::min(b.maxY, clip.maxY);
	}

	const double cw = static_cast<double>(canvasWidth);
	const double ch = static_cast<double>(canvasHeight);
	const double x0 = std::max(0.0, std::min(cw, b.minX));
	const double y0 = std::max(0.0, std::min(ch, b.minY));
	const double x1 = std::max(0.0, std::min(cw, b.maxX));
	const double y1 = std::max(0.0, std::min(ch, b.maxY));
	if (x1 <= x0 || y1 <= y0)
		return std::nullopt;

	const double nx = round4(clamp01(x0 / cw));
	const double ny = round4(clamp01(y0 / ch));
	const double nw = round4(clamp01((x1 - x0) / cw));
	const double nh = round4(clamp01((y1 - y0) / ch));
	if (nw < kMinVideoBox || nh < kMinVideoBox)
		return std::nullopt;

	// Ensure x + w <= 1 and y + h <= 1 after 4-decimal rounding.
	const double clampedW = round4(std::min(nw, 1.0 - nx));
	const double clampedH = round4(std::min(nh, 1.0 - ny));
	if (clampedW < kMinVideoBox || clampedH < kMinVideoBox)
		return std::nullopt;

	return RectF{nx, ny, clampedW, clampedH};
}

VideoSourceRole classifyVideoRole(const std::string &sourceId, const std::string &sourceName, const RectF &rect,
				  VideoSourceRole overrideRole)
{
	if (overrideRole != VideoSourceRole::Auto)
		return overrideRole;

	const std::string nameLower = toLowerAscii(sourceName);
	if (isKnownCameraId(sourceId)) {
		if (isLikelyCaptureCardName(nameLower))
			return VideoSourceRole::Screen;
		return VideoSourceRole::Cam;
	}

	if (isVtuberOrCamCandidateId(sourceId) && isLikelyCameraName(nameLower) && rect.area() <= 0.45)
		return VideoSourceRole::Cam;

	if (isKnownScreenId(sourceId))
		return VideoSourceRole::Screen;

	return VideoSourceRole::Ignore;
}

ResolvedSceneLayout resolveSceneLayout(const std::string &sceneName, int canvasWidth, int canvasHeight,
				       const std::vector<SceneVideoItem> &items, const RoleOverrides &overrides)
{
	ResolvedSceneLayout out;
	out.scene = sceneName;
	out.canvasWidth = canvasWidth;
	out.canvasHeight = canvasHeight;

	struct Entry {
		SceneVideoItem item;
		VideoSourceRole overrideRole = VideoSourceRole::Auto;
		VideoSourceRole effectiveRole = VideoSourceRole::Ignore;
		bool occluded = false;
	};

	std::vector<Entry> entries;
	entries.reserve(items.size());
	for (const SceneVideoItem &item : items) {
		if (item.rect.w < kMinVideoBox || item.rect.h < kMinVideoBox)
			continue;
		VideoSourceRole ov = VideoSourceRole::Auto;
		if (auto it = overrides.find(item.name); it != overrides.end())
			ov = it->second;
		Entry e;
		e.item = item;
		e.overrideRole = ov;
		e.effectiveRole = classifyVideoRole(item.sourceId, item.name, item.rect, ov);
		entries.push_back(std::move(e));
	}

	// Capture-card disambiguation: a full-canvas auto-classified camera behind a smaller camera is gameplay.
	for (size_t i = 0; i < entries.size(); ++i) {
		if (entries[i].overrideRole != VideoSourceRole::Auto ||
		    entries[i].effectiveRole != VideoSourceRole::Cam)
			continue;
		if (entries[i].item.rect.area() < 0.70)
			continue;
		bool smallerCamAbove = false;
		for (size_t j = 0; j < entries.size(); ++j) {
			if (i == j)
				continue;
			if (entries[j].effectiveRole == VideoSourceRole::Cam &&
			    entries[j].item.zOrder > entries[i].item.zOrder && entries[j].item.rect.area() < 0.55) {
				smallerCamAbove = true;
				break;
			}
		}
		if (smallerCamAbove)
			entries[i].effectiveRole = VideoSourceRole::Screen;
	}

	// Occlusion guard: skip any camera >= 90% covered by an opaque higher-z screen.
	for (size_t i = 0; i < entries.size(); ++i) {
		if (entries[i].effectiveRole != VideoSourceRole::Cam)
			continue;
		for (size_t j = 0; j < entries.size(); ++j) {
			if (i == j)
				continue;
			if (entries[j].effectiveRole == VideoSourceRole::Screen && !entries[j].item.chromaKeyed &&
			    entries[j].item.zOrder > entries[i].item.zOrder &&
			    overlapShare(entries[i].item.rect, entries[j].item.rect) >= 0.90) {
				entries[i].occluded = true;
				break;
			}
		}
	}

	std::vector<const Entry *> visibleCams;
	std::vector<const Entry *> visibleScreens;
	for (const Entry &e : entries) {
		if (e.effectiveRole == VideoSourceRole::Cam && !e.occluded)
			visibleCams.push_back(&e);
		else if (e.effectiveRole == VideoSourceRole::Screen)
			visibleScreens.push_back(&e);
	}

	// Ordered mode table:
	// 1. 0 or >= 2 visible cams -> fit
	// 2. 1 visible cam + visible screen -> crop if cam area >= 0.55, else stacked
	// 3. 1 visible cam + no visible screen -> crop if cam area >= 0.35, else fit
	if (visibleCams.size() == 1) {
		const RectF &cam = visibleCams[0]->item.rect;
		const double camArea = cam.area();
		if (!visibleScreens.empty()) {
			if (camArea >= 0.55) {
				out.mode = "crop";
				out.cam = cam;
				out.focusX = round4(clamp01(cam.x + cam.w / 2.0));
			} else {
				out.mode = "stacked";
				out.cam = cam;
				const Entry *primary = visibleScreens[0];
				for (const Entry *s : visibleScreens) {
					if (s->item.rect.area() > primary->item.rect.area() ||
					    (s->item.rect.area() == primary->item.rect.area() &&
					     s->item.zOrder > primary->item.zOrder)) {
						primary = s;
					}
				}
				const RectF &sr = primary->item.rect;
				const bool fullCanvas = sr.w >= kFullScreenSpan && sr.h >= kFullScreenSpan;
				if (!fullCanvas && sr.area() >= kMinSubScreenArea)
					out.screen = sr;
			}
		} else if (camArea >= 0.35) {
			out.mode = "crop";
			out.cam = cam;
			out.focusX = round4(clamp01(cam.x + cam.w / 2.0));
		} else {
			out.mode = "fit";
		}
	} else {
		out.mode = "fit";
	}

	// Build deduplicated source list for the UI (top-most first so primary sources appear at the top).
	std::vector<const Entry *> ordered;
	ordered.reserve(entries.size());
	for (const Entry &e : entries)
		ordered.push_back(&e);
	std::sort(ordered.begin(), ordered.end(), [](const Entry *a, const Entry *b) {
		auto rank = [](VideoSourceRole r) {
			switch (r) {
			case VideoSourceRole::Cam:
				return 0;
			case VideoSourceRole::Screen:
				return 1;
			default:
				return 2;
			}
		};
		const int ra = rank(a->effectiveRole);
		const int rb = rank(b->effectiveRole);
		if (ra != rb)
			return ra < rb;
		if (a->item.zOrder != b->item.zOrder)
			return a->item.zOrder > b->item.zOrder;
		return a->item.name < b->item.name;
	});

	std::unordered_set<std::string> seenNames;
	for (const Entry *e : ordered) {
		if (!seenNames.insert(e->item.name).second)
			continue;
		out.sources.push_back(ResolvedSourceInfo{
			e->item.name,
			e->item.sourceId,
			e->overrideRole,
			e->effectiveRole,
			e->item.rect,
			e->occluded,
		});
	}

	return out;
}

std::string truncateUtf8(const std::string &s, size_t maxBytes)
{
	if (s.size() <= maxBytes)
		return s;
	size_t n = maxBytes;
	while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80)
		--n;
	return s.substr(0, n);
}

std::string buildLayoutBody(const ResolvedSceneLayout &layout, bool streaming, const std::string &restreamKeyId)
{
	const std::string scene = truncateUtf8(layout.scene, 120);
	std::string out = "{\"scene\":\"" + jsonEscape(scene) + "\",\"mode\":\"" + jsonEscape(layout.mode) +
			  "\",\"streaming\":" + (streaming ? "true" : "false");
	if (layout.mode == "stacked" && layout.cam.has_value()) {
		out += ",\"cam\":" + formatRectJson(*layout.cam);
		if (layout.screen.has_value())
			out += ",\"screen\":" + formatRectJson(*layout.screen);
	} else if (layout.mode == "crop") {
		if (layout.cam.has_value())
			out += ",\"cam\":" + formatRectJson(*layout.cam);
		if (layout.focusX.has_value())
			out += ",\"focusX\":" + formatNumber4(*layout.focusX);
	}
	if (layout.canvasWidth >= 64 && layout.canvasHeight >= 64) {
		out += ",\"canvas\":{\"width\":" + std::to_string(layout.canvasWidth) +
		       ",\"height\":" + std::to_string(layout.canvasHeight) + "}";
	}
	if (streaming && layout.cleanScreen && !restreamKeyId.empty())
		out += ",\"cleanScreen\":true";
	if (!restreamKeyId.empty())
		out += ",\"restreamKeyId\":\"" + jsonEscape(restreamKeyId) + "\"";
	out += "}";
	return out;
}

std::string layoutSignature(const ResolvedSceneLayout &layout, bool streaming, const std::string &restreamKeyId)
{
	return buildLayoutBody(layout, streaming, restreamKeyId);
}

const char *roleToString(VideoSourceRole role)
{
	switch (role) {
	case VideoSourceRole::Cam:
		return "cam";
	case VideoSourceRole::Screen:
		return "screen";
	case VideoSourceRole::Ignore:
		return "ignore";
	case VideoSourceRole::Auto:
	default:
		return "auto";
	}
}

VideoSourceRole roleFromString(const std::string &s)
{
	if (s == "cam")
		return VideoSourceRole::Cam;
	if (s == "screen")
		return VideoSourceRole::Screen;
	if (s == "ignore")
		return VideoSourceRole::Ignore;
	return VideoSourceRole::Auto;
}

RoleOverrides parseRoleOverrides(const std::string &json)
{
	RoleOverrides out;
	size_t pos = 0;
	skipWs(json, pos);
	if (pos >= json.size() || json[pos] != '{')
		return out;
	++pos;
	while (pos < json.size()) {
		skipWs(json, pos);
		if (pos < json.size() && json[pos] == '}')
			break;
		std::string key;
		if (!parseJsonString(json, pos, key))
			break;
		skipWs(json, pos);
		if (pos >= json.size() || json[pos] != ':')
			break;
		++pos;
		skipWs(json, pos);
		if (pos < json.size() && json[pos] == '"') {
			std::string val;
			if (!parseJsonString(json, pos, val))
				break;
			const VideoSourceRole role = roleFromString(val);
			if (!key.empty() && role != VideoSourceRole::Auto)
				out[key] = role;
		} else if (!skipJsonValue(json, pos)) {
			break;
		}
		skipWs(json, pos);
		if (pos < json.size() && json[pos] == ',') {
			++pos;
			continue;
		}
		if (pos < json.size() && json[pos] == '}')
			break;
		break;
	}
	return out;
}

std::string serializeRoleOverrides(const RoleOverrides &overrides)
{
	std::vector<std::pair<std::string, VideoSourceRole>> sorted;
	sorted.reserve(overrides.size());
	for (const auto &[k, v] : overrides) {
		if (!k.empty() && v != VideoSourceRole::Auto)
			sorted.emplace_back(k, v);
	}
	std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.first < b.first; });

	std::string out = "{";
	bool first = true;
	for (const auto &[k, v] : sorted) {
		if (!first)
			out += ",";
		first = false;
		out += "\"" + jsonEscape(k) + "\":\"" + roleToString(v) + "\"";
	}
	out += "}";
	return out;
}

} // namespace stormclip
