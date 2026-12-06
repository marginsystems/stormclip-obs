/*
StormClip for OBS Studio
Copyright (C) 2026 Mergestorm, Inc. <contact@mergestorm.ai>
*/

#include "scene-layout.hpp"

#include <clocale>
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {

int failures = 0;

void check(bool cond, const char *msg)
{
	if (!cond) {
		std::cerr << "FAIL: " << msg << "\n";
		failures++;
	}
}

bool near(double a, double b, double eps = 1e-4)
{
	return std::fabs(a - b) <= eps;
}

stormclip::Mat4 makeTransform(float sx, float sy, float tx, float ty, float rotDeg = 0.0f)
{
	const float rad = rotDeg * 3.14159265f / 180.0f;
	const float c = std::cos(rad);
	const float s = std::sin(rad);
	stormclip::Mat4 m;
	// Matches libobs: scale -> rotate(z) -> translate (row-vector convention)
	m.m[0] = {sx * c, sx * s, 0.0f, 0.0f};
	m.m[1] = {-sy * s, sy * c, 0.0f, 0.0f};
	m.m[2] = {0.0f, 0.0f, 1.0f, 0.0f};
	m.m[3] = {tx, ty, 0.0f, 1.0f};
	return m;
}

} // namespace

int main()
{
	using namespace stormclip;

	// 1. Transform math: simple corner webcam + cropped dimensions
	{
		const Mat4 m = makeTransform(0.5f, 0.5f, 1440.0f, 720.0f);
		const auto r = computeItemCanvasRect(m, 960.0, 720.0, std::nullopt, 1920, 1080);
		check(r.has_value(), "corner webcam rect computed");
		check(near(r->x, 0.75) && near(r->y, 0.6667) && near(r->w, 0.25) && near(r->h, 0.3333),
		      "corner webcam normalized coords");
	}

	// 2. Transform math: nested group composition + bounds crop clipping
	{
		const Mat4 child = makeTransform(1.0f, 1.0f, 100.0f, 50.0f);
		const Mat4 parent = makeTransform(0.5f, 0.5f, 960.0f, 540.0f);
		const Mat4 combined = multiplyMat4(child, parent);
		// Child [0..400] x [0..200] -> in group [100..500] x [50..250] -> in canvas [1010..1210] x [565..665]
		const auto r = computeItemCanvasRect(combined, 400.0, 200.0, std::nullopt, 1920, 1080);
		check(r.has_value(), "grouped item rect computed");
		check(near(r->x, 1010.0 / 1920.0) && near(r->y, 565.0 / 1080.0) && near(r->w, 200.0 / 1920.0) &&
			      near(r->h, 100.0 / 1080.0),
		      "grouped item normalized coords");

		// Clip box crops overdraw to exact [960..1440] x [540..810]
		const Mat4 drawOver = makeTransform(1.0f, 1.0f, 900.0f, 540.0f);
		const Mat4 clipBox = makeTransform(480.0f, 270.0f, 960.0f, 540.0f);
		const auto clipped = computeItemCanvasRect(drawOver, 800.0, 270.0, clipBox, 1920, 1080);
		check(clipped.has_value(), "bounds-cropped rect computed");
		check(near(clipped->x, 0.5) && near(clipped->y, 0.5) && near(clipped->w, 0.25) &&
			      near(clipped->h, 0.25),
		      "bounds-cropped coords match clip box");
	}

	// 3. Transform math: rotation + off-canvas clamping + sub-3% rejection
	{
		const Mat4 rot = makeTransform(1.0f, 1.0f, 500.0f, 500.0f, 90.0f);
		const auto rr = computeItemCanvasRect(rot, 200.0, 100.0, std::nullopt, 1920, 1080);
		check(rr.has_value(), "rotated rect computed");
		check(near(rr->x, 400.0 / 1920.0) && near(rr->y, 500.0 / 1080.0) && near(rr->w, 100.0 / 1920.0) &&
			      near(rr->h, 200.0 / 1080.0),
		      "90-degree rotated AABB");

		const Mat4 tiny = makeTransform(1.0f, 1.0f, 0.0f, 0.0f);
		check(!computeItemCanvasRect(tiny, 20.0, 20.0, std::nullopt, 1920, 1080).has_value(),
		      "sub-3% tiny item ignored");
	}

	// 4. Role classification: OS cams, capture cards, VTuber windows, overlays, and manual overrides
	{
		const RectF small{0.72, 0.68, 0.25, 0.30};
		const RectF full{0.0, 0.0, 1.0, 1.0};
		check(classifyVideoRole("av_capture_input_v2", "FaceTime HD", small, VideoSourceRole::Auto) ==
			      VideoSourceRole::Cam,
		      "macOS webcam auto-classified as Cam");
		check(classifyVideoRole("dshow_input", "Elgato HD60 X", full, VideoSourceRole::Auto) ==
			      VideoSourceRole::Screen,
		      "capture card dshow_input auto-classified as Screen");
		check(classifyVideoRole("window_capture", "VTube Studio", small, VideoSourceRole::Auto) ==
			      VideoSourceRole::Cam,
		      "VTuber window auto-classified as Cam");
		check(classifyVideoRole("game_capture", "Valorant", full, VideoSourceRole::Auto) ==
			      VideoSourceRole::Screen,
		      "game_capture auto-classified as Screen");
		check(classifyVideoRole("browser_source", "Stream Alerts", small, VideoSourceRole::Auto) ==
			      VideoSourceRole::Ignore,
		      "browser alert overlay auto-ignored");
		check(classifyVideoRole("browser_source", "Guest Cam", small, VideoSourceRole::Cam) ==
			      VideoSourceRole::Cam,
		      "explicit Cam override wins over Ignore");
	}

	// 5. Ordered mode rules & capture-card disambiguation & occlusion
	{
		// Stacked: full-canvas game + corner cam (full-canvas screen omitted)
		const auto stackedFull =
			resolveSceneLayout("Gameplay", 1920, 1080,
					   {
						   {"Valorant", "game_capture", {0.0, 0.0, 1.0, 1.0}, 0, false},
						   {"Webcam", "dshow_input", {0.72, 0.65, 0.25, 0.30}, 1, false},
					   },
					   {});
		check(stackedFull.mode == "stacked", "game + corner cam resolves to stacked");
		check(stackedFull.cam.has_value() && near(stackedFull.cam->x, 0.72), "stacked carries exact cam");
		check(!stackedFull.screen.has_value(), "full-canvas screen omitted in stacked");

		// Screen >= 96% in width and height is omitted even when offset at x=0.03
		const auto offsetFullScreen =
			resolveSceneLayout("OffsetGame", 1920, 1080,
					   {
						   {"Game", "game_capture", {0.03, 0.03, 0.97, 0.97}, 0, false},
						   {"Webcam", "dshow_input", {0.72, 0.65, 0.25, 0.30}, 1, false},
					   },
					   {});
		check(offsetFullScreen.mode == "stacked" && !offsetFullScreen.screen.has_value(),
		      "0.97x0.97 screen at x=0.03 omitted as full-canvas");

		// Stacked with framed sub-screen (4:3 retro game beside overlays)
		const auto stackedFramed = resolveSceneLayout(
			"Retro", 1920, 1080,
			{
				{"RetroGame", "window_capture", {0.0, 0.0, 0.72, 1.0}, 0, false},
				{"Webcam", "av_capture_input_v2", {0.75, 0.05, 0.22, 0.28}, 1, false},
			},
			{});
		check(stackedFramed.mode == "stacked", "framed game + cam resolves to stacked");
		check(stackedFramed.screen.has_value() && near(stackedFramed.screen->w, 0.72),
		      "framed sub-screen preserved");

		// Rule 2 boundary: 1 cam + visible screen with cam >= 55% -> crop (not stacked!)
		const auto bigCamOverScreen =
			resolveSceneLayout("Reaction", 1920, 1080,
					   {
						   {"Desktop", "display_capture", {0.0, 0.0, 1.0, 1.0}, 0, false},
						   {"Webcam", "av_capture_input_v2", {0.10, 0.0, 0.80, 0.80}, 1, false},
					   },
					   {});
		check(bigCamOverScreen.mode == "crop", "1 cam >= 55% over screen resolves to crop");
		check(bigCamOverScreen.focusX.has_value() && near(*bigCamOverScreen.focusX, 0.5),
		      "crop focusX centered on cam");
		check(!bigCamOverScreen.screen.has_value(), "crop omits screen");

		// Rule 3: 1 cam with no screen >= 35% -> crop; < 35% -> fit
		const auto justChatting = resolveSceneLayout(
			"Just Chatting", 1920, 1080, {{"Sony A7", "dshow_input", {0.0, 0.0, 1.0, 1.0}, 0, false}}, {});
		check(justChatting.mode == "crop", "full cam with no screen resolves to crop");

		const auto smallUnscreened =
			resolveSceneLayout("Intermission", 1920, 1080,
					   {{"Webcam", "dshow_input", {0.75, 0.70, 0.20, 0.25}, 0, false}}, {});
		check(smallUnscreened.mode == "fit", "small cam < 35% with no screen resolves to fit");

		// Rule 1: 0 cams or >= 2 cams -> fit
		const auto brb = resolveSceneLayout(
			"BRB", 1920, 1080, {{"BRB Graphic", "image_source", {0.0, 0.0, 1.0, 1.0}, 0, false}}, {});
		check(brb.mode == "fit" && !brb.cam.has_value(), "0 cams resolves to fit");

		const auto dualCam =
			resolveSceneLayout("Podcast", 1920, 1080,
					   {
						   {"Host Cam", "dshow_input", {0.0, 0.2, 0.48, 0.6}, 0, false},
						   {"Guest Cam", "dshow_input", {0.52, 0.2, 0.48, 0.6}, 1, false},
					   },
					   {});
		check(dualCam.mode == "fit" && !dualCam.cam.has_value(), "2 cams resolves to fit");

		// Capture card disambiguation: unnamed full-canvas dshow_input behind a small corner cam
		const auto unnamedCaptureCard = resolveSceneLayout(
			"Console", 1920, 1080,
			{
				{"Video Capture Device", "dshow_input", {0.0, 0.0, 1.0, 1.0}, 0, false},
				{"Webcam", "dshow_input", {0.74, 0.68, 0.24, 0.28}, 1, false},
			},
			{});
		check(unnamedCaptureCard.mode == "stacked",
		      "unnamed full-canvas capture card behind smaller cam resolves to stacked");
		check(unnamedCaptureCard.cam.has_value() && near(unnamedCaptureCard.cam->x, 0.74),
		      "smaller top cam selected as facecam");

		// Occlusion guard: cam completely hidden behind an opaque higher-z screen
		const auto occludedCam =
			resolveSceneLayout("Fullscreen Game", 1920, 1080,
					   {
						   {"Webcam", "dshow_input", {0.72, 0.65, 0.25, 0.30}, 0, false},
						   {"Game", "game_capture", {0.0, 0.0, 1.0, 1.0}, 1, false},
					   },
					   {});
		check(occludedCam.mode == "fit", "cam occluded behind opaque screen resolves to fit");
	}

	// 6. JSON body serialization + role override roundtrip
	{
		ResolvedSceneLayout lay;
		lay.scene = "Game \"Live\"";
		lay.mode = "stacked";
		lay.cam = RectF{0.72, 0.65, 0.25, 0.3};
		lay.canvasWidth = 1920;
		lay.canvasHeight = 1080;
		const std::string body = buildLayoutBody(lay, true, "rs_AbCdEf123456");
		check(body.find("\"scene\":\"Game \\\"Live\\\"\"") != std::string::npos, "scene name JSON-escaped");
		check(body.find("\"mode\":\"stacked\"") != std::string::npos, "mode serialized");
		check(body.find("\"streaming\":true") != std::string::npos, "streaming serialized");
		check(body.find("\"restreamKeyId\":\"rs_AbCdEf123456\"") != std::string::npos,
		      "restreamKeyId serialized");
		check(body.find("\"canvas\":{\"width\":1920,\"height\":1080}") != std::string::npos,
		      "canvas serialized");
		check(body.find("\"cam\":{\"x\":0.72,\"y\":0.65,\"w\":0.25,\"h\":0.3}") != std::string::npos,
		      "cam numbers formatted with dot decimal");

		// Locale-independent JSON numbers even under a decimal-comma locale (if installed on host)
		const char *prevLoc = std::setlocale(LC_NUMERIC, nullptr);
		const std::string savedLoc = prevLoc ? prevLoc : "C";
		if (std::setlocale(LC_NUMERIC, "de_DE.UTF-8") || std::setlocale(LC_NUMERIC, "fr_FR.UTF-8")) {
			const std::string locBody = buildLayoutBody(lay, true, "");
			check(locBody.find("\"cam\":{\"x\":0.72,\"y\":0.65,\"w\":0.25,\"h\":0.3}") != std::string::npos,
			      "JSON numbers remain dot-decimal under decimal-comma locale");
			std::setlocale(LC_NUMERIC, savedLoc.c_str());
		}

		RoleOverrides ov;
		ov["Elgato \"PS5\""] = VideoSourceRole::Screen;
		ov["VTube Studio"] = VideoSourceRole::Cam;
		ov["Chat Overlay"] = VideoSourceRole::Ignore;
		ov["Default Source"] = VideoSourceRole::Auto;
		const std::string serialized = serializeRoleOverrides(ov);
		const RoleOverrides parsed = parseRoleOverrides(serialized);
		check(parsed.size() == 3, "Auto omitted on role override roundtrip");
		check(parsed.at("Elgato \"PS5\"") == VideoSourceRole::Screen, "Screen override preserved");
		check(parsed.at("VTube Studio") == VideoSourceRole::Cam, "Cam override preserved");
		check(parsed.at("Chat Overlay") == VideoSourceRole::Ignore, "Ignore override preserved");

		// Malformed single entry (null / nested / number) does not drop valid overrides
		const RoleOverrides partial =
			parseRoleOverrides("{\"Cam A\":\"cam\",\"Cam B\":null,\"Bad\":[1,2],\"Game\":\"screen\"}");
		check(partial.size() == 2 && partial.at("Cam A") == VideoSourceRole::Cam &&
			      partial.at("Game") == VideoSourceRole::Screen,
		      "valid overrides preserved when another entry has a non-string value");

		// Escaped UTF-16 surrogate pair decodes to valid 4-byte UTF-8 (emoji in OBS source name)
		const RoleOverrides emoji = parseRoleOverrides("{\"Camera \\uD83D\\uDE00\":\"cam\"}");
		check(emoji.size() == 1 && emoji.at(std::string("Camera \xF0\x9F\x98\x80")) == VideoSourceRole::Cam,
		      "surrogate pair decoded to valid UTF-8 source name");
	}

	if (failures == 0) {
		std::cout << "scene-layout tests passed\n";
		return 0;
	}
	return 1;
}
