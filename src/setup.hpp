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

// The preset put into OBS: a profile named StormClip that holds it, made as a copy of the profile
// in use, so the streamer's own profile is never changed. Call these on OBS's main thread.

#pragma once

#include "clean-audio.hpp"
#include "clean-video.hpp"
#include "preset.hpp"
#include "scene-layout.hpp"

#include <string>
#include <vector>

namespace stormclip {

/** The profile the preset lives in. */
extern const char *const kProfileName;

/** What OBS is set to stream with right now. */
struct Current {
	std::string profile;
	/** The encoder the preset would use on this machine; its id is empty when OBS has no H.264 encoder. */
	EncoderChoice encoder;
	/** The profile in use streams with the preset's encoder and numbers. */
	bool matches = false;
	/** A stream, a recording, the replay buffer or the virtual camera is running: OBS switches no profile then. */
	bool busy = false;
};

Current readCurrent();

enum class Outcome {
	/** The StormClip profile holds the preset and is the one in use. */
	Applied,
	/** Saved, but this OBS has no second profile to reload it through: it loads at the next start. */
	AppliedAfterRestart,
	Busy,
	NoEncoder,
	/** A step failed; OBS is back on the profile that was in use, which was never changed. */
	Failed,
	/** A step failed while the StormClip profile itself was in use: it may hold only part of the preset. */
	FailedInPlace,
};

struct Applied {
	Outcome outcome = Outcome::Failed;
	/** The profile that was in use before, when it was another one; it is left as it was. */
	std::string previousProfile;
	/** True when an existing StormClip profile was switched to rather than duplicated from previousProfile. */
	bool reusedExisting = false;
};

/** Make or update the StormClip profile, switch to it, and have OBS load it. */
Applied applyPreset();

/** Non-secret snapshot of the active profile's streaming service. */
struct CurrentService {
	std::string type;
	std::string server;
	/** Non-secret StormClip Restream key id (`rs_<id>`), or empty if not a StormClip key. */
	std::string keyId;
	bool hasKey = false;
};

CurrentService readCurrentService();

enum class ServiceOutcome {
	Applied,
	Busy,
	InvalidInput,
	Failed,
};

/**
 * Configure the StormClip profile's streaming service for StormClip Restream (`rtmp_custom`).
 * Never modifies any profile other than StormClip. If `streamKey` is empty, preserves the
 * existing StormClip Restream key in the StormClip profile while changing the edge server URL.
 */
ServiceOutcome applyRestreamService(const std::string &serverUrl, const std::string &streamKey);

/** Snapshot of Clean Clip Audio (OBS Custom Server VOD Track) in the StormClip profile. */
struct CleanAudioState {
	/** True only when the StormClip profile is currently active in OBS. */
	bool onStormClipProfile = false;
	/** True when StormClip is active, EnableCustomServerVodTrack is on, and a distinct clean track is enabled. */
	bool enabled = false;
	/** OBS 1-based live stream audio track (1..6). */
	int streamTrack = 1;
	/** OBS 1-based clean clip audio track (1..6, always != streamTrack). */
	int cleanTrack = 2;
	/** Configured bitrate for the clean clip audio track (kbps). */
	int cleanKbps = kCleanAudioKbps;
	bool busy = false;
	/** Active audio sources in the current scene collection (empty when another profile is active). */
	std::vector<AudioSourceEntry> sources;
};

CleanAudioState readCleanAudio();

enum class CleanAudioOutcome {
	Applied,
	AppliedAfterRestart,
	Busy,
	Failed,
	FailedInPlace,
};

struct CleanAudioResult {
	CleanAudioOutcome outcome = CleanAudioOutcome::Failed;
	std::string previousProfile;
	bool reusedExisting = false;
};

/**
 * Enable or disable Clean Clip Audio in the StormClip profile (never modifies any other profile).
 * Enabling switches to or duplicates into the StormClip profile, sets General/EnableCustomServerVodTrack
 * in OBS user config, configures the VOD track at 128 kbps on a track distinct from the live stream track,
 * and reloads the profile through a compatible second profile.
 */
CleanAudioResult setCleanAudioEnabled(bool enable);

/**
 * Route or exclude an OBS audio source on `cleanTrack` (1-based, 1..6) without altering `streamTrack`.
 * Safe to call live mid-stream. Returns false when tracks collide/are out of range or the source is missing.
 */
bool setAudioSourceExcludedFromClips(const std::string &sourceName, int streamTrack, int cleanTrack, bool excluded);

/**
 * Inspect the active OBS Program scene graph (recursively traversing groups and nested scenes,
 * safe in Studio Mode) and resolve the vertical clip layout with user role overrides applied.
 */
ResolvedSceneLayout readCurrentSceneLayout(const RoleOverrides &overrides);

/** Load persisted per-source video role overrides from `scene-roles.json` in OBS module config. */
RoleOverrides loadSceneRoleOverrides();

/** Persist per-source video role overrides to `scene-roles.json` in OBS module config. */
bool saveSceneRoleOverrides(const RoleOverrides &overrides);

/** Active stream preset: 4800 kbps main when Clean Facecam Layer is enabled, 6000 kbps otherwise. */
Preset activePreset();

/** Load persisted Clean Facecam Layer toggle (`clean-video.json`). */
bool loadCleanVideoEnabled();

/** Persist Clean Facecam Layer toggle (`clean-video.json`). */
bool saveCleanVideoEnabled(bool enabled);

/**
 * Enable or disable the Clean Facecam Layer (720p Track 1 @ 1200 kbps) and adjust the StormClip
 * profile's main Track 0 bitrate between 4800 and 6000 kbps so total upload stays at 6000 kbps.
 * Never modifies any profile other than StormClip.
 */
Applied setCleanVideoEnabled(bool enable);

/** Find a fallback facecam video source across the scene collection when the active scene has none. */
std::string findFallbackFacecamSourceName(const RoleOverrides &overrides);

} // namespace stormclip
