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

#include <cstdio>
#include <string>
#include <vector>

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

} // namespace

int main()
{
	// Track normalization (OBS 1-based 1..6).
	check(normalizeTrackIndex(0) == 1, "0 clamps to track 1");
	check(normalizeTrackIndex(-3) == 1, "negative clamps to track 1");
	check(normalizeTrackIndex(7) == 1, "7 clamps to track 1");
	for (int t = 1; t <= 6; ++t)
		check(normalizeTrackIndex(t) == t, "valid track stays unchanged");

	// Clean track is always distinct from the live stream track.
	check(pickCleanTrackIndex(1, 0) == 2, "stream track 1 defaults clean track to 2");
	check(pickCleanTrackIndex(1, 1) == 2, "colliding existing VOD track 1 moves to 2");
	check(pickCleanTrackIndex(1, 6) == 6, "valid distinct existing VOD track 6 is preserved");
	check(pickCleanTrackIndex(2, 0) == 3, "stream track 2 defaults clean track to 3");
	check(pickCleanTrackIndex(2, 2) == 3, "colliding existing VOD track 2 moves to 3");
	check(pickCleanTrackIndex(2, 1) == 1, "stream track 2 keeps distinct existing VOD track 1");
	check(pickCleanTrackIndex(0, 0) == 2, "invalid stream track normalizes to 1 -> clean 2");

	// Bitrate keys and mixer bitmasks (1-based track -> bit = track - 1).
	check(trackBitrateKey(1) == "Track1Bitrate", "Track1Bitrate");
	check(trackBitrateKey(2) == "Track2Bitrate", "Track2Bitrate");
	check(trackBitrateKey(6) == "Track6Bitrate", "Track6Bitrate");
	check(trackBitrateKey(99) == "Track1Bitrate", "invalid bitrate key falls back to Track1Bitrate");

	check(trackBit(0) == 0u, "track 0 has no mixer bit");
	check(trackBit(1) == 0x01u, "track 1 -> bit 0");
	check(trackBit(2) == 0x02u, "track 2 -> bit 1");
	check(trackBit(6) == 0x20u, "track 6 -> bit 5");
	check(trackBit(7) == 0u, "track 7 has no mixer bit");

	// Toggling Track 2 (clean) never touches Track 1 (live) or other tracks.
	const uint32_t allTracks = 0x3fu;
	const uint32_t noTrack2 = setTrackRouted(allTracks, 2, false);
	check(noTrack2 == 0x3du, "clearing track 2 clears only bit 1");
	check(isTrackRouted(noTrack2, 1), "track 1 stays routed");
	check(!isTrackRouted(noTrack2, 2), "track 2 is excluded");
	check(isTrackRouted(noTrack2, 3), "track 3 stays routed");
	check(setTrackRouted(noTrack2, 2, true) == allTracks, "re-enabling track 2 restores bit 1");
	check(setTrackRouted(allTracks, 0, false) == allTracks, "out-of-range track leaves mixers untouched");
	check(!isTrackRouted(allTracks, 0) && !isTrackRouted(allTracks, 7), "out-of-range track is not routed");

	// Music source heuristics.
	check(isLikelyMusicSourceName("Spotify"), "Spotify matches music hint");
	check(isLikelyMusicSourceName("Background Music"), "Background Music matches music hint");
	check(isLikelyMusicSourceName("LoFi BGM"), "BGM matches music hint");
	check(isLikelyMusicSourceName("Apple Music"), "Apple Music matches music hint");
	check(!isLikelyMusicSourceName("Mic/Aux"), "Mic/Aux is not music");
	check(!isLikelyMusicSourceName("Game Capture"), "Game Capture is not music");
	check(!isLikelyMusicSourceName("Desktop Audio"), "Desktop Audio is not music");

	// Ordering: excluded first, then likely music, then alphabetical.
	std::vector<AudioSourceEntry> list = {
		{"Mic/Aux", 0x3fu, true, false, false},       {"Spotify", 0x3fu, true, false, true},
		{"Desktop Audio", 0x3fu, true, false, false}, {"Browser Audio", 0x3du, true, true, false},
		{"Apple Music", 0x3fu, true, false, true},
	};
	sortAudioSources(list);
	check(list[0].name == "Browser Audio", "excluded source sorts first");
	check(list[1].name == "Apple Music", "likely music sorts ahead of ordinary sources alphabetically");
	check(list[2].name == "Spotify", "second likely music source");
	check(list[3].name == "Desktop Audio", "ordinary sources alphabetical");
	check(list[4].name == "Mic/Aux", "last ordinary source");

	// Source routing tags reflect both live-track and clean-track state.
	check(std::string(audioSourceTagKey(true, false)) == "Dock.CleanAudioLiveAndClips", "live + clips tag");
	check(std::string(audioSourceTagKey(true, true)) == "Dock.CleanAudioLiveOnly", "live only tag");
	check(std::string(audioSourceTagKey(false, false)) == "Dock.CleanAudioClipsOnly", "clips only tag");
	check(std::string(audioSourceTagKey(false, true)) == "Dock.CleanAudioOff", "not routed tag");

	if (failures)
		return 1;
	std::puts("clean-audio: all checks passed");
	return 0;
}
