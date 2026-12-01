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

// The StormClip stream settings: one set of numbers that Twitch, Kick and YouTube all take, and the
// encoder this machine should make them with. Nothing here touches OBS, so it is tested on its own
// (tests/preset-test.cpp).

#pragma once

#include <string>
#include <utility>
#include <vector>

namespace stormclip {

/** The numbers of the preset. Twitch caps a stream at 6000 kbps and all three ask for a keyframe every 2 seconds. */
struct Preset {
	int videoKbps = 6000;
	int keyframeSec = 2;
	int audioKbps = 160;
	/** The tallest picture sent. A larger canvas is scaled down to it, a smaller one is left alone. */
	int maxHeight = 1080;
};

struct EncoderChoice {
	/** OBS's id of the encoder; empty when this OBS has no H.264 encoder at all. */
	std::string id;
	/** What the dock calls it. */
	std::string label;
	bool hardware = false;
};

/**
 * The encoder for the stream, from the ids of the H.264 video encoders this OBS has: the graphics
 * chip's own encoder when there is one (it leaves the processor to the game), x264 otherwise.
 */
EncoderChoice pickEncoder(const std::vector<std::string> &h264Encoders);

/** One value of an encoder's settings. Encoders name the same thing differently, and type it differently. */
struct Setting {
	enum class Type { String, Int, Bool };
	std::string key;
	Type type = Type::String;
	std::string text;
	long long number = 0;
	bool flag = false;
};

/** The preset as that encoder's own settings: constant bitrate, the keyframe interval, High profile, no B-frames. */
std::vector<Setting> encoderSettings(const std::string &encoderId, const Preset &preset);

/** Whether this encoder id is an Apple VideoToolbox or VA-API encoder whose CBR support must be probed at runtime. */
bool needsCbrCapabilityCheck(const std::string &encoderId);

/** The output size for a canvas: the canvas itself, or scaled down to the preset's height with even sides. */
std::pair<int, int> fitOutput(int width, int height, int maxHeight);

} // namespace stormclip
