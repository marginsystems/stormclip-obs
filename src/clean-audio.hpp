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

// Pure track-selection and mixer-routing helpers for Clean Clip Audio (Enhanced RTMP v2
// multitrack audio via OBS's Custom Server VOD Track). Uses OBS's 1-based track numbers
// (1..6, mixer bit = 1u << (track - 1)), distinct from 0-based RTMP wire track indices
// (wire Track 0 = live mix, wire Track 1 = clean clip mix). Tested without OBS.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace stormclip {

/** Bitrate written to the clean clip audio track (kbps): ~1.5-2% overhead on a 6-8 Mbps stream. */
constexpr int kCleanAudioKbps = 128;
constexpr int kMinAudioTrack = 1;
constexpr int kMaxAudioTrack = 6;

/** Clamp an OBS 1-based audio track index into 1..6 (defaulting invalid values to 1). */
int normalizeTrackIndex(int track);

/**
 * Choose an OBS 1-based clean audio track (1..6) that is always distinct from `streamTrack`.
 * Preserves `existingVodTrack` when it is in 1..6 and differs from `streamTrack`; otherwise
 * picks Track 2 (OBS's default VOD track), or Track 3 when the stream already uses Track 2.
 */
int pickCleanTrackIndex(int streamTrack, int existingVodTrack);

/** OBS AdvOut config key for a 1-based audio track's bitrate, e.g. "Track2Bitrate". */
std::string trackBitrateKey(int track);

/** Mixer bitmask for an OBS 1-based audio track (1..6), or 0 when out of range. */
uint32_t trackBit(int track);

/** True when `mixers` routes audio onto the given 1-based OBS track (1..6). */
bool isTrackRouted(uint32_t mixers, int track);

/** Return `mixers` with the 1-based OBS track bit set (`routed == true`) or cleared (`routed == false`). */
uint32_t setTrackRouted(uint32_t mixers, int track, bool routed);

/** Snapshot of one OBS audio source for the Clean Clip Audio exclusion checklist. */
struct AudioSourceEntry {
	std::string name;
	uint32_t mixers = 0;
	/** True when this source is routed onto the live stream track. */
	bool onStreamTrack = true;
	/** True when this source is NOT routed onto the clean clip track. */
	bool excludedFromClips = false;
	/** Heuristic hint to surface music sources (Spotify, Music, BGM, etc.) first in the list. */
	bool likelyMusic = false;
};

/** Heuristic check for source names that commonly carry background music. */
bool isLikelyMusicSourceName(const std::string &name);

/** Order audio sources for the dock: excluded first, then likely music sources, then case-insensitive name. */
void sortAudioSources(std::vector<AudioSourceEntry> &sources);

/** Locale key describing where a source is actually routed across the live stream track and clean clip track. */
const char *audioSourceTagKey(bool onStreamTrack, bool excludedFromClips);

} // namespace stormclip
