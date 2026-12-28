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

#include "clean-video.hpp"

#include <cstdlib>
#include <iostream>

namespace {

int failed = 0;

void check(bool condition, const char *label)
{
	if (!condition) {
		std::cerr << "FAIL: " << label << "\n";
		++failed;
	}
}

void testCleanScreen()
{
	using stormclip::shouldAttachCleanScreen;
	const std::string server = "rtmp://sgp.clipswarm.ai/live";
	const std::string key = "rs_AbCdEf123456";
	check(shouldAttachCleanScreen(true, true, key, server), "dedicated opt-in on ClipSwarm");
	check(!shouldAttachCleanScreen(false, true, key, server), "screen off by default");
	check(!shouldAttachCleanScreen(true, false, key, server), "no gap in video slots");
	check(!shouldAttachCleanScreen(true, true, "", server), "requires restream key");
	check(!shouldAttachCleanScreen(true, true, key, server + ".example"), "no custom destination");
	check(!shouldAttachCleanScreen(true, true, key, "rtmp://sgp.clipswarm.ai@example.com/live"),
	      "no userinfo spoofing");
	stormclip::ResolvedSceneLayout report;
	const auto old = stormclip::layoutSignature(report, true, key);
	report.cleanScreen = true;
	check(stormclip::layoutSignature(report, true, key) != old, "layer change pushes telemetry");
	check(stormclip::buildLayoutBody(report, true, key).find("\"cleanScreen\":true") != std::string::npos,
	      "declares attached layer");
	check(stormclip::buildLayoutBody(report, false, key).find("cleanScreen") == std::string::npos,
	      "no stop declaration");
	check(stormclip::buildLayoutBody(report, true, "").find("cleanScreen") == std::string::npos,
	      "no direct declaration");
}

void testBitratePlan()
{
	const auto off = stormclip::cleanVideoBitratePlan(false);
	check(off.mainKbps == 6000 && off.facecamKbps == 0, "disabled plan keeps full 6000 kbps on main track");

	const auto on = stormclip::cleanVideoBitratePlan(true);
	check(on.mainKbps == 4800 && on.facecamKbps == 1200, "enabled plan splits 4800 main + 1200 facecam");
	check(on.mainKbps + on.facecamKbps == stormclip::kTotalVideoBudgetKbps, "total budget stays at 6000 kbps");
}

void testPickCleanFacecamSource()
{
	stormclip::ResolvedSceneLayout layout;
	layout.scene = "Gameplay";
	layout.sources.push_back({"Game",
				  "game_capture",
				  stormclip::VideoSourceRole::Auto,
				  stormclip::VideoSourceRole::Screen,
				  {0.0, 0.0, 1.0, 1.0},
				  false});
	layout.sources.push_back({"HiddenCam",
				  "av_capture_input_v2",
				  stormclip::VideoSourceRole::Auto,
				  stormclip::VideoSourceRole::Cam,
				  {0.7, 0.6, 0.25, 0.3},
				  true});
	layout.sources.push_back({"Facecam",
				  "av_capture_input_v2",
				  stormclip::VideoSourceRole::Auto,
				  stormclip::VideoSourceRole::Cam,
				  {0.7, 0.6, 0.25, 0.3},
				  false});

	check(stormclip::pickCleanFacecamSourceName(layout) == "Facecam",
	      "picks first visible non-occluded Cam source");

	layout.sources.pop_back();
	check(stormclip::pickCleanFacecamSourceName(layout).empty(), "returns empty when only occluded cam exists");
}

void testAttachPreconditions()
{
	check(stormclip::shouldAttachCleanFacecamTrack(true, true, "rs_AbCdEf123456", "Facecam"),
	      "allows attach when enabled on StormClip profile with Restream key and facecam");
	check(!stormclip::shouldAttachCleanFacecamTrack(false, true, "rs_AbCdEf123456", "Facecam"),
	      "blocks attach when disabled");
	check(!stormclip::shouldAttachCleanFacecamTrack(true, false, "rs_AbCdEf123456", "Facecam"),
	      "blocks attach outside StormClip profile");
	check(!stormclip::shouldAttachCleanFacecamTrack(true, true, "", "Facecam"),
	      "blocks attach without StormClip Restream key (never sends Track 1 to raw Twitch/Kick/YouTube)");
	check(!stormclip::shouldAttachCleanFacecamTrack(true, true, "rs_AbCdEf123456", ""),
	      "blocks attach without a facecam source");

	const auto activeRestream = stormclip::streamVideoBitratePlan(true, true, "rs_AbCdEf123456", "Facecam");
	check(activeRestream.mainKbps == 4800 && activeRestream.facecamKbps == 1200,
	      "splits 4800 + 1200 kbps when Restream + visible facecam will attach Track 1");

	const auto directKick = stormclip::streamVideoBitratePlan(true, true, "", "Facecam");
	check(directKick.mainKbps == 6000 && directKick.facecamKbps == 0,
	      "keeps full 6000 kbps on main track when streaming to a non-Restream service like direct Kick");

	const auto fitSceneNoCam = stormclip::streamVideoBitratePlan(true, true, "rs_AbCdEf123456", "");
	check(fitSceneNoCam.mainKbps == 6000 && fitSceneNoCam.facecamKbps == 0,
	      "keeps full 6000 kbps and skips Track 1 when the active scene has no visible facecam");

	const auto disabled = stormclip::streamVideoBitratePlan(false, true, "rs_AbCdEf123456", "Facecam");
	check(disabled.mainKbps == 6000 && disabled.facecamKbps == 0,
	      "keeps full 6000 kbps when Clean Facecam Layer is disabled");
}

void testStaleTrackDetachGuard()
{
	check(!stormclip::shouldDetachStaleCleanVideoTrack(true, true, false, false),
	      "does NOT detach Track 1 while RTMP connect is in flight (STREAMING_STARTING -> STREAMING_STARTED)");
	check(!stormclip::shouldDetachStaleCleanVideoTrack(true, false, true, false),
	      "does NOT detach Track 1 while OBS frontend reports streaming active");
	check(!stormclip::shouldDetachStaleCleanVideoTrack(true, false, false, true),
	      "does NOT detach Track 1 while the bound OBS output is active");
	check(!stormclip::shouldDetachStaleCleanVideoTrack(false, false, false, false),
	      "does nothing when Track 1 is not attached");
	check(stormclip::shouldDetachStaleCleanVideoTrack(true, false, false, false),
	      "detaches stale Track 1 once startup finished and both frontend and output are inactive");
}

void testConfigRoundTrip()
{
	check(!stormclip::parseCleanVideoConfig(""), "empty config defaults to false");
	check(!stormclip::parseCleanVideoConfig("not json"), "malformed config defaults to false");
	check(!stormclip::parseCleanVideoConfig("{}"), "missing enabled defaults to false");
	check(!stormclip::parseCleanVideoConfig(R"({"enabled":false})"), "explicit false parses false");
	check(stormclip::parseCleanVideoConfig(R"({"enabled":true})"), "explicit true parses true");
	check(stormclip::parseCleanVideoConfig(R"({"other":123, "enabled": true})"),
	      "ignores unknown fields before enabled");
	check(stormclip::parseCleanVideoConfig(R"({"other":[null, false, -1.5e2], "enabled": true})"),
	      "accepts valid nested JSON literals and numbers");
	check(!stormclip::parseCleanVideoConfig(R"({"other":garbage, "enabled": true})"),
	      "rejects malformed scalar tokens");
	check(!stormclip::parseCleanVideoConfig(R"({"other":01, "enabled": true})"),
	      "rejects invalid JSON leading-zero number");
	check(!stormclip::parseCleanVideoConfig(R"({"other":1., "enabled": true})"),
	      "rejects invalid JSON trailing-dot number");
	check(!stormclip::parseCleanVideoConfig(R"({"other":"\q", "enabled": true})"),
	      "rejects invalid JSON string escape");
	check(!stormclip::parseCleanVideoConfig(R"({"other":"\u123g", "enabled": true})"),
	      "rejects invalid JSON unicode escape");
	check(!stormclip::parseCleanVideoConfig("{\"other\":\"a\nb\", \"enabled\": true}"),
	      "rejects unescaped control character in string");
	check(!stormclip::parseCleanVideoConfig("{\v\"enabled\":true}"), "rejects non-JSON vertical-tab whitespace");
	check(!stormclip::parseCleanVideoConfig("{\f\"enabled\":true}"), "rejects non-JSON form-feed whitespace");
	check(stormclip::parseCleanVideoConfig(R"({"other":"ok\n\t\"\\\u0041", "enabled": true})"),
	      "accepts valid JSON string escapes");
	check(!stormclip::parseCleanVideoConfig(R"({"enabled":"true"})"), "rejects non-boolean enabled");
	check(!stormclip::parseCleanVideoConfig(R"({"enabled":true} garbage)"), "rejects trailing garbage");
	check(!stormclip::parseCleanVideoConfig(R"({"enabled":true}{"enabled":false})"),
	      "rejects concatenated objects");
	check(!stormclip::parseCleanVideoConfig(R"({"enabled":true,})"), "rejects trailing comma");
	check(stormclip::parseCleanVideoConfig("{\"enabled\":true}  \n"), "allows trailing whitespace");
	check(stormclip::parseCleanVideoConfig(stormclip::serializeCleanVideoConfig(true)), "round-trips true");
	check(!stormclip::parseCleanVideoConfig(stormclip::serializeCleanVideoConfig(false)), "round-trips false");
}

} // namespace

int main()
{
	testCleanScreen();
	testBitratePlan();
	testPickCleanFacecamSource();
	testAttachPreconditions();
	testStaleTrackDetachGuard();
	testConfigRoundTrip();
	if (failed > 0) {
		std::cerr << failed << " check(s) failed\n";
		return EXIT_FAILURE;
	}
	std::cout << "all clean-video checks passed\n";
	return EXIT_SUCCESS;
}
