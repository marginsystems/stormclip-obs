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

// Pure C++17 bitrate planner, source selector, and config serialization for the Clean Facecam
// Video Layer (Enhanced RTMP v2 Track 1 within the same 6 Mbps upload budget). Zero OBS or Qt
// dependencies so it is unit-tested directly (tests/clean-video-test.cpp).

#pragma once

#include "scene-layout.hpp"

#include <string>

namespace stormclip {

/** Total upload video budget shared between main composed stream (Track 0) and clean facecam (Track 1). */
constexpr int kTotalVideoBudgetKbps = 6000;
/** Main Track 0 bitrate when Clean Facecam Layer is enabled (4800 + 1200 = 6000 kbps). */
constexpr int kCleanVideoMainKbps = 4800;
/** Dedicated 720p clean facecam Track 1 bitrate (kbps). */
constexpr int kCleanFacecamKbps = 1200;
/** Dedicated clean facecam Track 1 output dimensions (16:9 HD). */
constexpr int kCleanFacecamWidth = 1280;
constexpr int kCleanFacecamHeight = 720;

// Never guess a hidden display or window capture.
inline constexpr const char *kCleanScreenScene = "ClipSwarm Clean Screen";
constexpr int kCleanScreenKbps = 2400;
bool shouldAttachCleanScreen(bool enabled, bool facecamAttached, const std::string &restreamKeyId,
			     const std::string &server);

struct CleanVideoBitratePlan {
	int mainKbps = kTotalVideoBudgetKbps;
	int facecamKbps = 0;
};

/** Compute Track 0 (main) and Track 1 (facecam) bitrates so total upload stays within 6000 kbps. */
CleanVideoBitratePlan cleanVideoBitratePlan(bool enabled);

/** Pick the active visible, non-occluded facecam source name from resolved OBS scene geometry, or empty if none. */
std::string pickCleanFacecamSourceName(const ResolvedSceneLayout &layout);

/**
 * True only when all safety preconditions for attaching Enhanced RTMP v2 Track 1 hold:
 * feature enabled, StormClip profile active, streaming to a verified StormClip Restream key
 * (never direct to Twitch/Kick/YouTube), and a facecam source is available.
 */
bool shouldAttachCleanFacecamTrack(bool enabled, bool onStormClipProfile, const std::string &restreamKeyId,
				   const std::string &camSourceName);

/**
 * Compute the exact Track 0 and Track 1 bitrates for a stream start: splits 4800 + 1200 kbps only
 * when Track 1 will actually attach on the StormClip profile; keeps full 6000 kbps on Track 0 for
 * non-Restream destinations (e.g. direct Kick), no-facecam scenes (`mode: "fit"`), or disabled toggle.
 */
CleanVideoBitratePlan streamVideoBitratePlan(bool enabled, bool onStormClipProfile, const std::string &restreamKeyId,
					     const std::string &visibleCamSourceName);

/**
 * True only when Dock::refresh() may safely clean up an attached Track 1 controller.
 * Must stay false while a stream start is in flight (WAN RTMP connect takes 0.5-2s before OBS
 * marks the output active), and while streaming or the bound output is active.
 */
bool shouldDetachStaleCleanVideoTrack(bool attached, bool streamingStarting, bool frontendStreamingActive,
				      bool outputActive);

/** Parse `clean-video.json` (`{"enabled":true|false}`). Returns false on empty or malformed input. */
bool parseCleanVideoConfig(const std::string &json);

/** Serialize `clean-video.json`. */
std::string serializeCleanVideoConfig(bool enabled);

} // namespace stormclip
