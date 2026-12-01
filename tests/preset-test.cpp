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

#include <cstdio>
#include <string>

using namespace stormclip;

namespace {

int failures = 0;

void check(bool ok, const char *what)
{
	if (ok)
		return;
	failures++;
	std::fprintf(stderr, "FAILED: %s\n", what);
}

const Setting *find(const std::vector<Setting> &settings, const std::string &key)
{
	for (const Setting &setting : settings) {
		if (setting.key == key)
			return &setting;
	}
	return nullptr;
}

} // namespace

int main()
{
	const Preset preset;

	// The hardware encoder wins over x264, whatever order OBS lists them in.
	check(pickEncoder({"obs_x264", "obs_nvenc_h264_tex"}).id == "obs_nvenc_h264_tex", "NVENC over x264");
	check(pickEncoder({"obs_x264", "ffmpeg_nvenc"}).id == "ffmpeg_nvenc", "FFmpeg NVENC over x264");
	check(pickEncoder({"obs_nvenc_h264_tex", "ffmpeg_nvenc"}).id == "obs_nvenc_h264_tex",
	      "obs-nvenc over FFmpeg NVENC");
	check(pickEncoder({"obs_x264", "com.apple.videotoolbox.videoencoder.ave.avc"}).hardware, "Apple over x264");
	// Intel Mac VideoToolbox (h264.gva) has no CBR in OBS, so x264 wins.
	check(pickEncoder({"obs_x264", "com.apple.videotoolbox.videoencoder.h264.gva"}).id == "obs_x264",
	      "Intel Apple VT falls back to x264");
	check(pickEncoder({"obs_qsv11_v2", "h264_texture_amf", "obs_x264"}).id == "h264_texture_amf", "AMD over Intel");
	check(pickEncoder({"obs_x264", "ffmpeg_vaapi_tex"}).id == "ffmpeg_vaapi_tex", "VA-API over x264");
	check(pickEncoder({"obs_qsv11_v2", "ffmpeg_vaapi_tex"}).id == "obs_qsv11_v2", "QSV over VA-API");
	check(pickEncoder({"obs_x264"}).id == "obs_x264" && !pickEncoder({"obs_x264"}).hardware, "x264 alone");
	check(pickEncoder({"ffmpeg_openh264"}).id == "ffmpeg_openh264" && !pickEncoder({"ffmpeg_openh264"}).hardware,
	      "OpenH264 fallback when x264 is absent");
	check(pickEncoder({"ffmpeg_openh264", "obs_x264"}).id == "obs_x264", "x264 over OpenH264");
	// An encoder this plugin does not know is never chosen, and no encoder is an empty choice.
	check(pickEncoder({"some_other_h264"}).id.empty(), "unknown encoder");
	check(pickEncoder({}).id.empty(), "no encoder");

	// Each CBR-capable encoder gets the same numbers under its own names.
	for (const char *id : {"com.apple.videotoolbox.videoencoder.ave.avc", "obs_nvenc_h264_tex", "ffmpeg_nvenc",
			       "h264_texture_amf", "obs_qsv11_v2", "ffmpeg_vaapi_tex", "obs_x264"}) {
		const std::vector<Setting> settings = encoderSettings(id, preset);
		const Setting *rate = find(settings, "rate_control");
		const Setting *bitrate = find(settings, "bitrate");
		const Setting *keyint = find(settings, "keyint_sec");
		check(rate && rate->text == "CBR", "constant bitrate");
		check(bitrate && bitrate->number == 6000, "6000 kbps");
		check(keyint && keyint->number == 2, "keyframe every 2 seconds");
	}
	const std::vector<Setting> apple = encoderSettings("com.apple.videotoolbox.videoencoder.ave.avc", preset);
	check(find(apple, "bframes") && find(apple, "bframes")->type == Setting::Type::Bool &&
		      !find(apple, "bframes")->flag,
	      "Apple: B-frames is a switch, off");
	const std::vector<Setting> nvenc = encoderSettings("obs_nvenc_h264_tex", preset);
	check(find(nvenc, "bf") && find(nvenc, "bf")->type == Setting::Type::Int && find(nvenc, "bf")->number == 0,
	      "NVENC: B-frames is a count, 0");
	const std::vector<Setting> qsv = encoderSettings("obs_qsv11_v2", preset);
	check(find(qsv, "bframes") && find(qsv, "bframes")->type == Setting::Type::Int &&
		      find(qsv, "bframes")->number == 0,
	      "Intel: B-frames is a count, 0");
	const std::vector<Setting> vaapi = encoderSettings("ffmpeg_vaapi_tex", preset);
	check(find(vaapi, "profile") && find(vaapi, "profile")->type == Setting::Type::Int &&
		      find(vaapi, "profile")->number == 100,
	      "VA-API: profile is FF_PROFILE_H264_HIGH (100)");
	check(find(vaapi, "bf") && find(vaapi, "bf")->type == Setting::Type::Int && find(vaapi, "bf")->number == 0,
	      "VA-API: B-frames is a count, 0");
	const std::vector<Setting> x264 = encoderSettings("obs_x264", preset);
	check(find(x264, "preset") != nullptr, "x264 gets a speed");
	check(find(x264, "bf") && find(x264, "bf")->type == Setting::Type::Int && find(x264, "bf")->number == 0,
	      "x264: B-frames is a count, 0");
	const std::vector<Setting> openh264 = encoderSettings("ffmpeg_openh264", preset);
	check(find(openh264, "rate_control") == nullptr, "OpenH264 has no rate_control setting");
	check(find(openh264, "bitrate") && find(openh264, "bitrate")->number == 6000, "OpenH264: 6000 kbps");
	check(find(openh264, "profile") && find(openh264, "profile")->text == "high", "OpenH264: high profile");
	check(needsCbrCapabilityCheck("com.apple.videotoolbox.videoencoder.ave.avc"), "Apple VT checks CBR at runtime");
	check(needsCbrCapabilityCheck("ffmpeg_vaapi_tex"), "VA-API checks CBR at runtime");
	check(!needsCbrCapabilityCheck("obs_nvenc_h264_tex"), "NVENC needs no CBR runtime check");

	// A canvas at or under 1080p is left alone; a larger one is scaled to 1080 with even sides.
	check(fitOutput(1920, 1080, 1080) == std::make_pair(1920, 1080), "1080p stays");
	check(fitOutput(1280, 720, 1080) == std::make_pair(1280, 720), "720p stays");
	check(fitOutput(2560, 1440, 1080) == std::make_pair(1920, 1080), "1440p to 1080p");
	check(fitOutput(3440, 1440, 1080) == std::make_pair(2580, 1080), "ultrawide keeps its shape");
	check(fitOutput(1080, 1920, 1080) == std::make_pair(606, 1080), "a tall canvas gets an even width");
	check(fitOutput(0, 0, 1080) == std::make_pair(0, 0), "no size stays no size");

	if (failures)
		return 1;
	std::puts("preset: all checks passed");
	return 0;
}
