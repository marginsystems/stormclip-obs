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

#include "preset.hpp"

#include <string>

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

} // namespace stormclip
