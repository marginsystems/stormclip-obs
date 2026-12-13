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

#include "api-model.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failed = 0;

void check(bool ok, const char *what)
{
	if (!ok) {
		std::cerr << "FAIL: " << what << "\n";
		++failed;
	}
}

void testParseRestreamView()
{
	const std::string json = R"({
		"server": "rtmp://ny.stormclip.live/live",
		"servers": [
			{"name": "New York", "url": "rtmp://ny.stormclip.live/live"},
			{"name": "Singapore", "url": "rtmp://sg.stormclip.live/live"}
		],
		"key": {"id": "rs_abc123", "createdAt": 1764600000000},
		"relay": true,
		"live": true,
		"since": 1764601234000,
		"video": "1920x1080 60fps",
		"kbps": 5940,
		"title": "Building StormClip \"Live\"!",
		"targets": [
			{"platform": "twitch", "name": "Twitch", "saved": true, "on": true, "status": "live", "channel": {"id": "foo", "name": "FooStream", "from": "account"}},
			{"platform": "kick", "name": "Kick", "saved": true, "on": true, "status": "error", "error": "Check key", "channel": {"id": "bar", "name": "bar", "from": "saved"}},
			{"platform": "youtube", "name": "YouTube", "saved": false, "on": false, "channel": null}
		]
	})";

	auto view = stormclip::parseRestreamView(json);
	check(view.has_value(), "restream view parses");
	if (!view)
		return;
	check(!view->locked, "not locked");
	check(view->server == "rtmp://ny.stormclip.live/live", "primary server");
	check(view->servers.size() == 2, "two edge servers parsed");
	check(view->servers[1].name == "Singapore", "second edge name");
	check(view->keyId == "rs_abc123", "key id parsed");
	check(view->relay && view->live, "relay and live flags");
	check(view->sinceMs == 1764601234000LL, "since timestamp");
	check(view->kbps == 5940, "live bitrate");
	check(view->title == "Building StormClip \"Live\"!", "unescaped title");
	check(view->targets.size() == 3, "three targets parsed");
	check(view->targets[0].status == "live" && view->targets[0].channelName == "FooStream", "twitch target");
	check(view->targets[1].status == "error" && view->targets[1].error == "Check key", "kick error target");
	check(!view->targets[2].saved && view->targets[2].channelName.empty(), "youtube unsaved target");

	auto locked = stormclip::parseRestreamView(R"({"locked": true})");
	check(locked.has_value() && locked->locked, "locked view parsed");

	auto singleServer =
		stormclip::parseRestreamView(R"({"server":"rtmp://main.stormclip.live/live","targets":[]})");
	check(singleServer.has_value() && singleServer->servers.size() == 1 &&
		      singleServer->servers[0].url == "rtmp://main.stormclip.live/live",
	      "single server fallback populates servers list");

	check(!stormclip::parseRestreamView("not json").has_value(), "malformed json rejected");
	check(!stormclip::parseRestreamView("[]").has_value(), "array rejected for object");
	check(!stormclip::parseRestreamView(R"({"title":"\uDC00"})").has_value(), "unpaired low surrogate rejected");

	auto hugeNums =
		stormclip::parseRestreamView(R"({"server":"rtmp://a/b","since":1e100,"kbps":1e30,"targets":[]})");
	check(hugeNums.has_value() && hugeNums->sinceMs == 0 && hugeNums->kbps == 0,
	      "out-of-range JSON numbers fall back safely instead of overflowing");
}

void testParseRestreamKey()
{
	const std::string json = R"({
		"server": "rtmp://ny.stormclip.live/live",
		"key": {"id": "rs_xyz999", "createdAt": 1764600000000},
		"streamKey": "rs_xyz999?pass=supersecretvalue",
		"targets": []
	})";
	auto res = stormclip::parseRestreamKeyResult(json);
	check(res.has_value(), "restream key result parses");
	if (res) {
		check(res->view.keyId == "rs_xyz999", "view key id");
		check(res->streamKey == "rs_xyz999?pass=supersecretvalue", "streamKey extracted");
	}
	check(!stormclip::parseRestreamKeyResult(R"({"server":"rtmp://a/b"})").has_value(),
	      "missing streamKey rejected");
}

void testParseLiveAndClip()
{
	const std::string liveJson = R"({
		"recordings": [
			{"id": "wait_kick_foo", "channel": "foo", "platform": "kick", "status": "queued", "waiting": true, "recordedSec": 0},
			{"id": "rec_other", "channel": "other", "platform": "twitch", "status": "recording", "recordedSec": 120},
			{"id": "rec_restream", "channel": "mychan", "platform": "kick", "status": "recording", "recordedSec": 90, "restream": {"key": "rs_abc"}}
		]
	})";
	auto recs = stormclip::parseLiveRecordings(liveJson);
	check(recs.has_value() && recs->size() == 3, "three recordings parsed");
	if (recs) {
		auto picked = stormclip::pickActiveRecording(*recs);
		check(picked.has_value() && picked->id == "rec_restream", "prefers active restream recording");
	}

	std::vector<stormclip::LiveRecording> endedOnly = {
		{"rec_1", "a", "kick", "ended", false, true, 600},
		{"wait_1", "b", "twitch", "queued", true, false, 0},
	};
	check(!stormclip::pickActiveRecording(endedOnly).has_value(), "ignores ended and waiting recordings");

	auto clip = stormclip::parseClipResult(R"({"jobId":"job_12345","view":{}})");
	check(clip.has_value() && clip->jobId == "job_12345", "clip result jobId");
	check(!stormclip::parseClipResult(R"({"error":"not ready"})").has_value(), "clip error rejected");
	check(stormclip::parseErrorMessage(R"({"error":"Nothing has been recorded yet."})") ==
		      "Nothing has been recorded yet.",
	      "error message extracted");
}

void testServiceMatchingAndValidation()
{
	check(stormclip::isAllowedApiUrl("https://stormclip.live/v1/restream"), "allows https API URL");
	check(stormclip::isAllowedApiUrl("http://localhost:8787/v1/restream"), "allows http localhost with port");
	check(stormclip::isAllowedApiUrl("http://127.0.0.1:8787/v1/live"), "allows http 127.0.0.1 with port");
	check(stormclip::isAllowedApiUrl("http://[::1]:8787/v1/live"), "allows http IPv6 loopback");
	check(!stormclip::isAllowedApiUrl("http://localhost.evil.com/v1/restream"),
	      "rejects localhost subdomain spoofing over http");
	check(!stormclip::isAllowedApiUrl("http://127.0.0.1.evil.com/v1/restream"),
	      "rejects 127.0.0.1 subdomain spoofing over http");
	check(!stormclip::isAllowedApiUrl("http://localhost@evil.com/v1/restream"),
	      "rejects userinfo spoofing over http");
	check(!stormclip::isAllowedApiUrl("http://stormclip.live/v1/restream"), "rejects cleartext remote http");
	check(!stormclip::isAllowedApiUrl("ftp://stormclip.live/v1/restream"), "rejects non-http scheme");

	check(stormclip::isValidRtmpUrl("rtmp://ny.stormclip.live/live"), "valid rtmp url");
	check(stormclip::isValidRtmpUrl("rtmps://ny.stormclip.live/live"), "valid rtmps url");
	check(!stormclip::isValidRtmpUrl("https://stormclip.live/live"), "rejects https as rtmp");
	check(!stormclip::isValidRtmpUrl("rtmp://ny.stormclip.live"), "rejects rtmp without path");
	check(!stormclip::isValidRtmpUrl("rtmp://ny.stormclip.live/live bad"), "rejects whitespace in url");
	check(!stormclip::isValidRtmpUrl(" rtmp://ny.stormclip.live/live "), "rejects padded rtmp url");
	check(!stormclip::isValidRtmpUrl("rtmp://?token=/live"), "rejects query slash without host/path");
	check(!stormclip::isValidRtmpUrl("rtmp://ny.stormclip.live/?a=1"), "rejects empty path before query");
	check(!stormclip::isValidRtmpUrl("rtmp://:1935/live"), "rejects port-only rtmp authority");
	check(!stormclip::isValidRtmpUrl("rtmp://ny.stormclip.live:abc/live"), "rejects non-numeric port");
	check(stormclip::isValidRtmpUrl("rtmp://ny.stormclip.live:1935/live"), "allows explicit valid rtmp port");
	check(!stormclip::isValidRtmpUrl("rtmp://[not-an-ip]/live"), "rejects malformed bracketed IP literal");
	check(!stormclip::isValidRtmpUrl("rtmp://-edge.stormclip.live/live"), "rejects leading hyphen DNS label");
	check(!stormclip::isValidRtmpUrl("rtmp://edge-.stormclip.live/live"), "rejects trailing hyphen DNS label");
	check(stormclip::isValidRtmpUrl("rtmp://[2001:db8::1]:1935/live"), "allows valid IPv6 literal with port");
	check(stormclip::isValidRtmpUrl("rtmp://[::ffff:192.0.2.1]/live"), "allows IPv4-mapped IPv6 literal");
	check(stormclip::isValidRtmpUrl("rtmp://[64:ff9b::192.0.2.33]:1935/live"),
	      "allows IPv4-embedded IPv6 literal with port");
	check(stormclip::isValidRtmpUrl("rtmp://[0:0:0:0:0:ffff:192.0.2.1]/live"),
	      "allows full IPv4-embedded IPv6 literal");
	check(!stormclip::isValidRtmpUrl("rtmp://[::ffff:192.0.2.999]/live"),
	      "rejects out-of-range octet in IPv4-embedded IPv6 literal");
	check(!stormclip::isValidRtmpUrl("rtmp://[1:2:3:4:5:6::192.0.2.1]/live"),
	      "rejects over-long compressed IPv4-embedded IPv6 literal");

	check(stormclip::normalizeRtmpUrl("  RTMP://NY.StormClip.Live/live/ ") == "rtmp://ny.stormclip.live/live",
	      "normalizes scheme, host, and trailing slash");
	check(stormclip::normalizeRtmpUrl("rtmp://ny.stormclip.live/live?token=x/") ==
		      "rtmp://ny.stormclip.live/live?token=x/",
	      "preserves trailing slash inside query string");
	check(stormclip::normalizeRtmpUrl("rtmp://ny.stormclip.live/live/?token=x/") ==
		      "rtmp://ny.stormclip.live/live?token=x/",
	      "strips trailing path slash before query while preserving query slash");

	check(stormclip::extractRestreamKeyId("rs_abc123?pass=secret") == "rs_abc123", "extracts rs_ key id");
	check(stormclip::extractRestreamKeyId(" rs_abc123?pass=secret ").empty(), "rejects padded restream key");
	check(stormclip::extractRestreamKeyId("live_12345_twitchkey").empty(), "ignores non-restream key");
	check(stormclip::extractRestreamKeyId("rs_abc123?pass=").empty(), "rejects empty pass");

	stormclip::RestreamView view;
	view.server = "rtmp://ny.stormclip.live/live";
	view.servers = {{"New York", "rtmp://ny.stormclip.live/live"}, {"Singapore", "rtmp://sg.stormclip.live/live"}};
	view.keyId = "rs_abc123";

	check(stormclip::matchingServerName("rtmp://sg.stormclip.live/live/", view) == "Singapore",
	      "matches Singapore edge");
	check(stormclip::matchesRestreamService("rtmp_custom", "rtmp://sg.stormclip.live/live", "rs_abc123", view),
	      "matches matching custom service");
	check(!stormclip::matchesRestreamService("rtmp_common", "rtmp://sg.stormclip.live/live", "rs_abc123", view),
	      "rejects non-custom service type");
	check(!stormclip::matchesRestreamService("rtmp_custom", "rtmp://sg.stormclip.live/live", "rs_other", view),
	      "rejects mismatched key id");
	check(!stormclip::matchesRestreamService("rtmp_custom", "rtmp://live.twitch.tv/app", "rs_abc123", view),
	      "rejects non-StormClip server");
}

void testBodiesApiKeyAndRedaction()
{
	check(stormclip::buildTitleBody("Line 1\n\"Quote\" \\") == R"({"title":"Line 1\n\"Quote\" \\"})",
	      "title body JSON escaping");
	check(stormclip::buildClipBody(1) == R"({"minutes":1})", "clip body 1m");
	check(stormclip::buildClipBody(0) == R"({"minutes":1})", "clip body clamps min");
	check(stormclip::buildClipBody(999) == R"({"minutes":60})", "clip body clamps max");

	check(stormclip::isPlausibleApiKey("sck_abcdef123456.secret987654"), "accepts plausible API key");
	check(stormclip::extractApiKeyPrefix("sck_abcdef123456.secret987654") == "sck_abcdef123456",
	      "extracts non-secret API key prefix");
	check(stormclip::extractApiKeyPrefix("sck_nodot").empty(), "empty prefix for malformed key");
	check(!stormclip::isPlausibleApiKey("sck_nodot"), "rejects key without dot");
	check(!stormclip::isPlausibleApiKey("not_a_key.12345"), "rejects wrong prefix");
	check(!stormclip::isPlausibleApiKey("sck_abc.def ghi"), "rejects spaces in API key");
	check(!stormclip::isPlausibleApiKey(" sck_abcdef123456.secret987654 "), "rejects padded API key");

	const std::string redacted =
		stormclip::redactSecrets("auth Bearer sck_123456.abcdef and key rs_abc?pass=mysecret123 ok");
	check(redacted.find("abcdef") == std::string::npos, "API key secret redacted");
	check(redacted.find("mysecret123") == std::string::npos, "restream pass redacted");
	check(redacted.find("sck_[redacted]") != std::string::npos, "API key marker present");
	check(redacted.find("?pass=[redacted]") != std::string::npos, "pass marker present");
}

void testTitleSyncParsingAndSummary()
{
	// 1. Both Twitch and Kick connected and synced, YouTube manual
	const std::string syncedJson = R"({
		"server": "rtmp://ny.stormclip.live/live",
		"title": "Ranked grind",
		"targets": [
			{"platform": "twitch", "name": "Twitch", "saved": true, "on": true, "info": {"title": null, "connectable": true, "account": {"name": "foo"}, "sent": {"at": 1764601234000}}},
			{"platform": "kick", "name": "Kick", "saved": true, "on": true, "info": {"title": null, "connectable": true, "account": {"name": "bar"}, "sent": {"at": 1764601235000}}},
			{"platform": "youtube", "name": "YouTube", "saved": true, "on": true, "info": {"title": null, "connectable": false, "account": null}}
		]
	})";
	auto synced = stormclip::parseRestreamView(syncedJson);
	check(synced.has_value(), "synced view parses");
	if (synced) {
		check(synced->targets[0].info.hasInfo && synced->targets[0].info.connected &&
			      synced->targets[0].info.sent && synced->targets[0].info.sentAtMs == 1764601234000LL,
		      "twitch target info parsed");
		check(!synced->targets[2].info.connectable && !synced->targets[2].info.connected,
		      "youtube target info parsed");
		check(stormclip::summarizeTitleSync(*synced) ==
			      "Updated Twitch and Kick. YouTube must be set manually.",
		      "synced + manual summary");
	}

	// 2. Clips-only / unconnected Twitch & Kick + YouTube manual -> never claims Updated
	const std::string unconnectedJson = R"({
		"server": "rtmp://ny.stormclip.live/live",
		"title": "Evening stream",
		"targets": [
			{"platform": "twitch", "name": "Twitch", "saved": true, "on": true, "info": {"title": null, "connectable": true, "account": null, "linked": {"name": "foo"}}},
			{"platform": "kick", "name": "Kick", "saved": true, "on": true, "info": {"title": null, "connectable": true, "account": null}},
			{"platform": "youtube", "name": "YouTube", "saved": true, "on": true, "info": {"title": null, "connectable": false, "account": null}}
		]
	})";
	auto unconnected = stormclip::parseRestreamView(unconnectedJson);
	check(unconnected.has_value(), "unconnected view parses");
	if (unconnected) {
		check(unconnected->targets[0].info.linkedForClips && !unconnected->targets[0].info.connected,
		      "linked-for-clips parsed");
		check(stormclip::summarizeTitleSync(*unconnected) ==
			      "Saved in StormClip only. Connect Twitch and Kick in StormClip Dashboard to sync titles. "
			      "YouTube must be set manually.",
		      "unconnected summary reports Saved in StormClip only");
	}

	// 3. Partial success + revoked token (account null, sent.error present without duplicate prefix/period)
	const std::string revokedJson = R"({
		"server": "rtmp://ny.stormclip.live/live",
		"title": "Patch day",
		"targets": [
			{"platform": "twitch", "name": "Twitch", "saved": true, "on": true, "info": {"title": null, "connectable": true, "account": {"name": "foo"}, "sent": {"at": 1000}}},
			{"platform": "kick", "name": "Kick", "saved": true, "on": true, "info": {"title": null, "connectable": true, "account": null, "sent": {"at": 1001, "error": "Kick took StormClip's access away. Connect Kick again."}}},
			{"platform": "youtube", "name": "YouTube", "saved": true, "on": true, "info": {"title": null, "connectable": false, "account": null}}
		]
	})";
	auto revoked = stormclip::parseRestreamView(revokedJson);
	check(revoked.has_value(), "revoked view parses");
	if (revoked) {
		check(!revoked->targets[1].info.connected &&
			      revoked->targets[1].info.sentError ==
				      "Kick took StormClip's access away. Connect Kick again.",
		      "revoked sent.error parsed even with account null");
		check(stormclip::summarizeTitleSync(*revoked) ==
			      "Updated Twitch. Kick took StormClip's access away. Connect Kick again. YouTube must be set manually.",
		      "revoked token error surfaced cleanly without duplicate prefix or period");
	}

	// 4. Platform errors without label prefix or trailing period
	const std::string failedJson = R"({
		"server": "rtmp://ny.stormclip.live/live",
		"title": "Too long title",
		"targets": [
			{"platform": "twitch", "name": "Twitch", "saved": true, "on": true, "info": {"title": null, "connectable": true, "account": {"name": "foo"}, "sent": {"at": 1000, "error": "Title too long"}}},
			{"platform": "kick", "name": "Kick", "saved": true, "on": true, "info": {"title": null, "connectable": true, "account": {"name": "bar"}, "sent": {"at": 1000, "error": "Rate limited"}}}
		]
	})";
	auto failedView = stormclip::parseRestreamView(failedJson);
	check(failedView.has_value(), "failed view parses");
	if (failedView) {
		check(stormclip::summarizeTitleSync(*failedView) == "Twitch: Title too long. Kick: Rate limited.",
		      "prefixes errors lacking platform name and ensures single trailing period");
	}

	// 5. Custom per-destination title override + pending connected target
	const std::string overrideJson = R"({
		"server": "rtmp://ny.stormclip.live/live",
		"title": "Shared title",
		"targets": [
			{"platform": "twitch", "name": "Twitch", "saved": true, "on": true, "info": {"title": "Custom Twitch title", "connectable": true, "account": {"name": "foo"}, "sent": {"at": 1000}}},
			{"platform": "kick", "name": "Kick", "saved": true, "on": true, "info": {"title": null, "connectable": true, "account": {"name": "bar"}}},
			{"platform": "youtube", "name": "YouTube", "saved": true, "on": true, "info": {"title": null, "connectable": false, "account": null}}
		]
	})";
	auto overrideView = stormclip::parseRestreamView(overrideJson);
	check(overrideView.has_value(), "override view parses");
	if (overrideView) {
		check(overrideView->targets[0].info.ownTitle == "Custom Twitch title", "ownTitle parsed");
		check(stormclip::summarizeTitleSync(*overrideView) ==
			      "Saved in StormClip only. Not sent to Kick yet. Twitch keeps its own title. YouTube must be set manually.",
		      "custom own title and pending target reported accurately");
	}

	// 6. Empty title cleared (with and without platform errors), locked view, and missing title field
	stormclip::RestreamView emptyTitle;
	emptyTitle.hasTitle = true;
	emptyTitle.title = "   ";
	check(stormclip::summarizeTitleSync(emptyTitle) == "Stream title cleared.", "empty title cleared summary");

	const std::string clearedWithErrorJson = R"({
		"server": "rtmp://ny.stormclip.live/live",
		"title": "",
		"targets": [
			{"platform": "kick", "name": "Kick", "saved": true, "on": true, "info": {"title": null, "connectable": true, "account": null, "sent": {"at": 1001, "error": "Kick took StormClip's access away. Connect Kick again."}}}
		]
	})";
	auto clearedWithError = stormclip::parseRestreamView(clearedWithErrorJson);
	check(clearedWithError.has_value() && clearedWithError->hasTitle, "empty string title sets hasTitle");
	if (clearedWithError) {
		check(stormclip::summarizeTitleSync(*clearedWithError) ==
			      "Stream title cleared. Kick took StormClip's access away. Connect Kick again.",
		      "empty title still surfaces platform sentError");
	}

	auto missingTitle = stormclip::parseRestreamView(R"({"server":"rtmp://a/b","targets":[]})");
	check(missingTitle.has_value() && !missingTitle->hasTitle, "omitted title leaves hasTitle false");

	auto lockedView = stormclip::parseRestreamView(R"({"locked": true})");
	check(lockedView.has_value() && lockedView->locked && !lockedView->hasTitle &&
		      stormclip::summarizeTitleSync(*lockedView).empty(),
	      "locked view leaves hasTitle false and empty summary");

	stormclip::RestreamView legacyView;
	legacyView.hasTitle = true;
	legacyView.title = "Hello";
	legacyView.targets.push_back({"twitch", "Twitch", true, true, "", "", "", {}});
	check(stormclip::summarizeTitleSync(legacyView) == "Saved in StormClip.",
	      "fallback when server omits info objects");
}

} // namespace

void testAccountNameAndStreamRoute()
{
	using stormclip::StreamRoute;
	using stormclip::streamRoute;

	auto open = stormclip::parseRestreamView(
		R"({"account": {"name": " ann_tv "}, "server": "rtmp://ny.test/live", "key": {"id": "rs_ann"}})");
	check(open && open->accountName == "ann_tv", "reads the account's name");
	auto locked = stormclip::parseRestreamView(R"({"locked": true, "account": {"name": "ann_tv"}})");
	check(locked && locked->locked && locked->accountName == "ann_tv", "reads the name beside locked");
	for (const char *json : {R"({"server": "rtmp://ny.test/live"})", R"({"locked": true})", R"({"account": null})",
				 R"({"account": {"name": 7}})", R"({"account": "ann"})"}) {
		auto view = stormclip::parseRestreamView(json);
		check(view && view->accountName.empty(), "no name when the server sends none it can show");
	}

	check(open && streamRoute("rs_ann", true, *open) == StreamRoute::Restream, "this account's key");
	check(open && streamRoute("rs_bob", true, *open) == StreamRoute::OtherKey, "another account's key");
	check(open && streamRoute("", true, *open) == StreamRoute::Elsewhere, "a platform's own key");
	check(open && streamRoute("", false, *open) == StreamRoute::NotSet, "no key in OBS");
	check(locked && streamRoute("rs_bob", true, *locked) == StreamRoute::Unknown, "no Restream to compare with");
	// An account that never made a key: any Restream key in OBS is someone else's.
	stormclip::RestreamView fresh;
	check(streamRoute("rs_bob", true, fresh) == StreamRoute::OtherKey, "a key before this account has one");
}

static void testSignIn()
{
	using stormclip::SignInStatus;
	auto begun = stormclip::parseSignInStart(R"({"id": "abc_-9", "code": "KX4-7QM", "expiresIn": 600})");
	check(begun && begun->id == "abc_-9" && begun->code == "KX4-7QM" && begun->expiresInSec == 600,
	      "reads a sign-in that began");
	for (const char *json :
	     {"", "[]", R"({"id": "a", "code": "KX4-7QM"})", R"({"id": "", "code": "KX4-7QM", "expiresIn": 600})",
	      R"({"id": "a", "code": "KX4&x=1", "expiresIn": 600})",
	      R"({"id": "a", "code": "kx4-7qm", "expiresIn": 600})", R"({"id": "a", "code": "KX", "expiresIn": 600})",
	      R"({"id": "a", "code": "KX4-7QM", "expiresIn": 0})", R"({"id": 7, "code": "KX4-7QM", "expiresIn": 600})"})
		check(!stormclip::parseSignInStart(json), "refuses a sign-in of the wrong shape");

	auto waiting = stormclip::parseSignInWait(R"({"status": "waiting"})");
	check(waiting && waiting->status == SignInStatus::Waiting, "still waiting");
	auto yes = stormclip::parseSignInWait(
		R"({"status": "approved", "keyId": "Ab3_-xyz9012", "account": {"name": "ann_tv"}})");
	check(yes && yes->status == SignInStatus::Approved && yes->keyId == "Ab3_-xyz9012",
	      "approved, with its key id");
	auto no = stormclip::parseSignInWait(R"({"status": "denied"})");
	check(no && no->status == SignInStatus::Denied, "turned down");
	auto late = stormclip::parseSignInWait(R"({"status": "expired"})");
	check(late && late->status == SignInStatus::Expired, "over");
	for (const char *json : {"", "{}", R"({"status": "maybe"})", R"({"status": "approved"})",
				 R"({"status": "approved", "keyId": "short"})",
				 R"({"status": "approved", "keyId": "Ab3.-xyz9012"})", R"({"status": 1})"})
		check(!stormclip::parseSignInWait(json), "refuses an answer it cannot use");

	check(stormclip::buildSignInBody("obs-mac", "00ff") == R"({"client":"obs-mac","keyHash":"00ff"})",
	      "the body that starts a sign-in");
	check(stormclip::buildSignInIdBody("a\"b") == R"({"id":"a\"b"})", "the request id is escaped");
	const std::string key = "sck_Ab3_-xyz9012." + std::string(43, 'k');
	check(stormclip::isPlausibleApiKey(key), "the key put together from both halves is one the dock takes");
}

int main()
{
	testParseRestreamView();
	testParseRestreamKey();
	testParseLiveAndClip();
	testServiceMatchingAndValidation();
	testBodiesApiKeyAndRedaction();
	testTitleSyncParsingAndSummary();
	testAccountNameAndStreamRoute();
	testSignIn();
	if (failed > 0) {
		std::cerr << failed << " check(s) failed\n";
		return EXIT_FAILURE;
	}
	std::cout << "all api-model checks passed\n";
	return EXIT_SUCCESS;
}
