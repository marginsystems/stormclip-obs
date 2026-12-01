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
	check(pickEncoder({"obs_x264", "com.apple.videotoolbox.videoencoder.ave.avc"}).hardware, "Apple over x264");
	check(pickEncoder({"obs_qsv11_v2", "h264_texture_amf", "obs_x264"}).id == "h264_texture_amf", "AMD over Intel");
	check(pickEncoder({"obs_x264"}).id == "obs_x264" && !pickEncoder({"obs_x264"}).hardware, "x264 alone");
	// An encoder this plugin does not know is never chosen, and no encoder is an empty choice.
	check(pickEncoder({"some_other_h264"}).id.empty(), "unknown encoder");
	check(pickEncoder({}).id.empty(), "no encoder");

	// Each encoder gets the same numbers under its own names.
	for (const char *id : {"com.apple.videotoolbox.videoencoder.ave.avc", "obs_nvenc_h264_tex", "h264_texture_amf",
			       "obs_qsv11_v2", "obs_x264"}) {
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
	check(find(qsv, "bframes") && find(qsv, "bframes")->type == Setting::Type::Int, "Intel: B-frames is a count");
	check(find(encoderSettings("obs_x264", preset), "preset") != nullptr, "x264 gets a speed");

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
