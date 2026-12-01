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

#include "preset.hpp"

#include <algorithm>

namespace stormclip {

namespace {

enum class Family { AppleVT, Nvenc, Amf, Qsv, Vaapi, X264, OpenH264, Unknown };

const char *const kAppleVTPrefix = "com.apple.videotoolbox.videoencoder";
// FF_PROFILE_H264_HIGH / AV_PROFILE_H264_HIGH from FFmpeg's libavcodec.
constexpr long long kVaapiH264HighProfile = 100;

struct Known {
	const char *id;
	const char *label;
	bool hardware;
};

// In the order they are preferred. The ids are OBS's own (31.1 and later).
// Intel Mac VideoToolbox (h264.gva) is intentionally omitted: OBS's mac-videotoolbox only supports
// CBR on Apple Silicon with macOS 13+, so Intel Macs fall back to x264 for true CBR.
const Known kKnown[] = {
	{"com.apple.videotoolbox.videoencoder.ave.avc", "Apple hardware H.264", true},
	{"obs_nvenc_h264_tex", "NVIDIA hardware H.264", true},
	{"ffmpeg_nvenc", "NVIDIA hardware H.264", true},
	{"h264_texture_amf", "AMD hardware H.264", true},
	{"obs_qsv11_v2", "Intel hardware H.264", true},
	{"ffmpeg_vaapi_tex", "VA-API hardware H.264", true},
	{"obs_x264", "x264 (software)", false},
	{"ffmpeg_openh264", "OpenH264 (software)", false},
};

Family familyOf(const std::string &id)
{
	if (id.rfind(kAppleVTPrefix, 0) == 0)
		return Family::AppleVT;
	if (id == "obs_nvenc_h264_tex" || id == "ffmpeg_nvenc")
		return Family::Nvenc;
	if (id == "h264_texture_amf")
		return Family::Amf;
	if (id == "obs_qsv11_v2")
		return Family::Qsv;
	if (id == "ffmpeg_vaapi_tex")
		return Family::Vaapi;
	if (id == "obs_x264")
		return Family::X264;
	if (id == "ffmpeg_openh264")
		return Family::OpenH264;
	return Family::Unknown;
}

Setting text(const char *key, const char *value)
{
	Setting s;
	s.key = key;
	s.type = Setting::Type::String;
	s.text = value;
	return s;
}

Setting number(const char *key, long long value)
{
	Setting s;
	s.key = key;
	s.type = Setting::Type::Int;
	s.number = value;
	return s;
}

Setting flag(const char *key, bool value)
{
	Setting s;
	s.key = key;
	s.type = Setting::Type::Bool;
	s.flag = value;
	return s;
}

} // namespace

EncoderChoice pickEncoder(const std::vector<std::string> &h264Encoders)
{
	for (const Known &known : kKnown) {
		if (std::find(h264Encoders.begin(), h264Encoders.end(), known.id) != h264Encoders.end())
			return {known.id, known.label, known.hardware};
	}
	return {};
}

std::vector<Setting> encoderSettings(const std::string &encoderId, const Preset &preset)
{
	const Family family = familyOf(encoderId);

	std::vector<Setting> settings = {
		number("bitrate", preset.videoKbps),
		number("keyint_sec", preset.keyframeSec),
	};
	if (family != Family::OpenH264)
		settings.push_back(text("rate_control", "CBR"));
	if (family == Family::Vaapi)
		settings.push_back(number("profile", kVaapiH264HighProfile));
	else
		settings.push_back(text("profile", "high"));

	// B-frames off: a frame is then sent in the order it is shown, which every ingest and relay takes.
	switch (family) {
	case Family::AppleVT:
		settings.push_back(flag("bframes", false));
		break;
	case Family::Nvenc:
	case Family::Amf:
	case Family::Vaapi:
		settings.push_back(number("bf", 0));
		break;
	case Family::Qsv:
		settings.push_back(number("bframes", 0));
		break;
	case Family::X264:
		// The speed OBS itself starts with: the fastest that still looks right at this bitrate.
		settings.push_back(text("preset", "veryfast"));
		settings.push_back(number("bf", 0));
		break;
	case Family::OpenH264:
		// OpenH264 emits no B-frames and uses fixed quality/bitrate rate control.
		break;
	case Family::Unknown:
		break;
	}
	return settings;
}

bool needsCbrCapabilityCheck(const std::string &encoderId)
{
	const Family family = familyOf(encoderId);
	return family == Family::AppleVT || family == Family::Vaapi;
}

std::pair<int, int> fitOutput(int width, int height, int maxHeight)
{
	if (width <= 0 || height <= 0 || height <= maxHeight)
		return {width, height};
	// Encoders want even sides; rounding the width down keeps it inside the canvas's shape.
	int scaled = static_cast<int>(static_cast<long long>(width) * maxHeight / height);
	scaled -= scaled % 2;
	return {std::max(scaled, 2), maxHeight - maxHeight % 2};
}

} // namespace stormclip
