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

#include "clean-audio.hpp"

#include <algorithm>
#include <cctype>

namespace stormclip {

namespace {

std::string toLowerAscii(const std::string &s)
{
	std::string out;
	out.reserve(s.size());
	for (unsigned char c : s)
		out.push_back(static_cast<char>(std::tolower(c)));
	return out;
}

const char *const kMusicKeywords[] = {
	"music", "spotify", "soundcloud", "tidal",    "deezer", "pandora",
	"bgm",   "pretzel", "monstercat", "epidemic", "radio",  "itunes",
};

} // namespace

int normalizeTrackIndex(int track)
{
	if (track < kMinAudioTrack || track > kMaxAudioTrack)
		return kMinAudioTrack;
	return track;
}

int pickCleanTrackIndex(int streamTrack, int existingVodTrack)
{
	const int live = normalizeTrackIndex(streamTrack);
	if (existingVodTrack >= kMinAudioTrack && existingVodTrack <= kMaxAudioTrack && existingVodTrack != live)
		return existingVodTrack;
	return live != 2 ? 2 : 3;
}

std::string trackBitrateKey(int track)
{
	return "Track" + std::to_string(normalizeTrackIndex(track)) + "Bitrate";
}

uint32_t trackBit(int track)
{
	if (track < kMinAudioTrack || track > kMaxAudioTrack)
		return 0u;
	return 1u << static_cast<unsigned>(track - 1);
}

bool isTrackRouted(uint32_t mixers, int track)
{
	const uint32_t bit = trackBit(track);
	return bit != 0u && (mixers & bit) != 0u;
}

uint32_t setTrackRouted(uint32_t mixers, int track, bool routed)
{
	const uint32_t bit = trackBit(track);
	if (bit == 0u)
		return mixers;
	return routed ? (mixers | bit) : (mixers & ~bit);
}

bool isLikelyMusicSourceName(const std::string &name)
{
	const std::string lower = toLowerAscii(name);
	for (const char *kw : kMusicKeywords) {
		if (lower.find(kw) != std::string::npos)
			return true;
	}
	return false;
}

void sortAudioSources(std::vector<AudioSourceEntry> &sources)
{
	std::sort(sources.begin(), sources.end(), [](const AudioSourceEntry &a, const AudioSourceEntry &b) {
		if (a.excludedFromClips != b.excludedFromClips)
			return a.excludedFromClips > b.excludedFromClips;
		if (a.likelyMusic != b.likelyMusic)
			return a.likelyMusic > b.likelyMusic;
		const std::string la = toLowerAscii(a.name);
		const std::string lb = toLowerAscii(b.name);
		if (la != lb)
			return la < lb;
		return a.name < b.name;
	});
}

const char *audioSourceTagKey(bool onStreamTrack, bool excludedFromClips)
{
	if (onStreamTrack)
		return excludedFromClips ? "Dock.CleanAudioLiveOnly" : "Dock.CleanAudioLiveAndClips";
	return excludedFromClips ? "Dock.CleanAudioOff" : "Dock.CleanAudioClipsOnly";
}

} // namespace stormclip
