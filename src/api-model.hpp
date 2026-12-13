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

// Pure StormClip API data types, JSON parsing/serialization, and Restream matching helpers.
// Nothing here touches OBS or Qt, so it is tested standalone in tests/api-model-test.cpp.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace stormclip {

struct ServerChoice {
	std::string name;
	std::string url;
};

struct RestreamTargetInfo {
	bool hasInfo = false;
	std::string ownTitle;
	bool connectable = false;
	bool connected = false;
	bool linkedForClips = false;
	bool sent = false;
	int64_t sentAtMs = 0;
	std::string sentError;
};

struct RestreamTarget {
	std::string platform; // "twitch", "kick", "youtube"
	std::string name;
	bool saved = false;
	bool on = false;
	std::string status; // "", "starting", "live", "reconnecting", "error"
	std::string error;
	std::string channelName;
	RestreamTargetInfo info;
};

struct RestreamView {
	bool locked = false;
	/** What to call this account in the dock: a channel's name or the account's. Empty when the server does not say. */
	std::string accountName;
	std::string server;
	std::vector<ServerChoice> servers;
	std::string keyId;
	bool relay = false;
	bool live = false;
	int64_t sinceMs = 0;
	std::string video;
	int kbps = 0;
	std::string error;
	bool hasTitle = false;
	std::string title;
	std::vector<RestreamTarget> targets;
};

struct RestreamKeyResult {
	RestreamView view;
	std::string streamKey;
};

struct LiveRecording {
	std::string id;
	std::string channel;
	std::string platform;
	std::string status; // "queued", "starting", "recording", "ending", "ended"
	bool waiting = false;
	bool isRestream = false;
	int recordedSec = 0;
};

struct ClipResult {
	std::string jobId;
};

/** A browser sign-in that has begun: the request's id, which only this dock knows, and the code to show. */
struct SignInStart {
	std::string id;
	std::string code;
	int expiresInSec = 0;
};

enum class SignInStatus { Waiting, Approved, Denied, Expired };

struct SignInWait {
	SignInStatus status = SignInStatus::Waiting;
	/** The new key's public half, when approved. */
	std::string keyId;
};

/** Parse GET /v1/restream JSON into RestreamView. Returns std::nullopt on malformed JSON. */
std::optional<RestreamView> parseRestreamView(const std::string &json);

/** Parse POST /v1/restream/key JSON into RestreamView + streamKey. */
std::optional<RestreamKeyResult> parseRestreamKeyResult(const std::string &json);

/** Parse GET /v1/live JSON into recordings list. */
std::optional<std::vector<LiveRecording>> parseLiveRecordings(const std::string &json);

/** Parse POST /v1/live/:id/clip JSON into ClipResult. */
std::optional<ClipResult> parseClipResult(const std::string &json);

/** Parse POST /v1/device JSON. Nothing when the id or the code has a shape it should not: the code goes into a web address. */
std::optional<SignInStart> parseSignInStart(const std::string &json);

/** Parse POST /v1/device/wait JSON. Nothing for a status this version does not know or a key id that is none. */
std::optional<SignInWait> parseSignInWait(const std::string &json);

/** Extract {"error": "..."} message from a StormClip API error body, or empty string if absent. */
std::string parseErrorMessage(const std::string &json);

/** Build JSON request bodies safely escaped for UTF-8 strings. */
std::string buildTitleBody(const std::string &title);
std::string buildClipBody(int minutes);
std::string buildSignInBody(const std::string &client, const std::string &keyHash);
std::string buildSignInIdBody(const std::string &id);

/** Validate that a server URL is a safe rtmp:// or rtmps:// ingest URL with a path. */
bool isValidRtmpUrl(const std::string &url);

/**
 * Validate that an API request URL uses https://, or http:// strictly to loopback
 * (`localhost` or `127.0.0.1` with exact host boundary and no userinfo).
 */
bool isAllowedApiUrl(const std::string &url);

/** Normalize an RTMP URL for comparison (trim whitespace, lowercase scheme+host, strip trailing slash). */
std::string normalizeRtmpUrl(const std::string &url);

/**
 * Extract the non-secret key id from a StormClip ingest stream key ("rs_<id>?pass=<secret>" -> "rs_<id>").
 * Returns empty string if the key is not a StormClip Restream key.
 */
std::string extractRestreamKeyId(const std::string &streamKey);

/**
 * Find the server choice in `view` matching `obsServerUrl`, if any.
 * Returns the server's friendly name (or "StormClip" when only `view.server` is present), or empty if no match.
 */
std::string matchingServerName(const std::string &obsServerUrl, const RestreamView &view);

/**
 * True when OBS's current rtmp_custom service points to one of `view`'s servers AND its key prefix matches
 * `view.keyId`.
 */
bool matchesRestreamService(const std::string &serviceType, const std::string &obsServerUrl,
			    const std::string &obsKeyId, const RestreamView &view);

/** Where OBS's current stream settings send the stream, against the account the dock is connected to. */
enum class StreamRoute {
	Restream,  // through this account's Restream key
	OtherKey,  // a Restream key that is not this account's: another account's, or one that was replaced
	Elsewhere, // straight to a platform or another server
	NotSet,    // no stream key in OBS yet
	Unknown,   // this account has no Restream to compare with
};

StreamRoute streamRoute(const std::string &obsKeyId, bool obsHasKey, const RestreamView &view);

/** Summarize per-destination title sync results from a RestreamView returned by PUT /v1/restream/title. */
std::string summarizeTitleSync(const RestreamView &view);

/** Pick the best active recording to clip from GET /v1/live (active restream recording first, then any active). */
std::optional<LiveRecording> pickActiveRecording(const std::vector<LiveRecording> &recordings);

/** Validate a StormClip API key format ("sck_<prefix>.<secret>", non-empty, no whitespace/control chars). */
bool isPlausibleApiKey(const std::string &key);

/** Extract the non-secret key id prefix ("sck_<id>") from a plausible API key, or empty if invalid. */
std::string extractApiKeyPrefix(const std::string &key);

/** Redact StormClip API keys (`sck_...`) and Restream secrets (`?pass=...`) before logging. */
std::string redactSecrets(const std::string &text);

} // namespace stormclip
