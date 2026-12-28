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

// Pure OBS scene-graph layout resolution, coordinate math, role classification, and JSON helpers.
// Nothing here touches OBS or Qt, so it is tested standalone in tests/scene-layout-test.cpp.

#pragma once

#include <array>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace stormclip {

enum class VideoSourceRole {
	Auto,
	Cam,
	Screen,
	Ignore,
};

/** Normalized [0..1] rectangle on the OBS base canvas, rounded to 4 decimal places. */
struct RectF {
	double x = 0.0;
	double y = 0.0;
	double w = 0.0;
	double h = 0.0;

	double area() const { return w * h; }
};

/** Row-major 4x4 matrix matching libobs `struct matrix4` (`m[0]=x, m[1]=y, m[2]=z, m[3]=t`). */
struct Mat4 {
	std::array<std::array<float, 4>, 4> m = {{
		{1.0f, 0.0f, 0.0f, 0.0f},
		{0.0f, 1.0f, 0.0f, 0.0f},
		{0.0f, 0.0f, 1.0f, 0.0f},
		{0.0f, 0.0f, 0.0f, 1.0f},
	}};
};

/** Row-vector composition `child * parent`, matching libobs `matrix4_mul(&out, &child, &parent)`. */
Mat4 multiplyMat4(const Mat4 &child, const Mat4 &parent);

/**
 * Project a cropped source rectangle `[0, croppedWidth] x [0, croppedHeight]` through its accumulated
 * `drawTransform` onto the OBS canvas (`canvasWidth` x `canvasHeight`), optionally intersecting with
 * `clipBoxTransform([0,1]^2)` when OBS bounds-cropping (`OBS_BOUNDS_SCALE_OUTER` or `crop_to_bounds`)
 * clips the drawn pixels. Returns std::nullopt when empty or smaller than 3% of the canvas on a side.
 */
std::optional<RectF> computeItemCanvasRect(const Mat4 &drawTransform, double croppedWidth, double croppedHeight,
					   const std::optional<Mat4> &clipBoxTransform, int canvasWidth,
					   int canvasHeight);

/** One visible video scene item captured in bottom-to-top z-order (`zOrder` increases upward). */
struct SceneVideoItem {
	std::string name;
	std::string sourceId;
	RectF rect;
	int zOrder = 0;
	bool chromaKeyed = false;
};

/** One video source's classified state for the Clip Layout dock card. */
struct ResolvedSourceInfo {
	std::string name;
	std::string sourceId;
	VideoSourceRole overrideRole = VideoSourceRole::Auto;
	VideoSourceRole effectiveRole = VideoSourceRole::Ignore;
	RectF rect;
	bool occluded = false;
};

/** Resolved vertical layout for the active OBS Program scene. */
struct ResolvedSceneLayout {
	std::string scene;
	std::string mode = "fit"; // "stacked", "crop", or "fit"
	std::optional<RectF> cam;
	std::optional<RectF> screen;
	std::optional<double> focusX;
	int canvasWidth = 0;
	int canvasHeight = 0;
	std::vector<ResolvedSourceInfo> sources;
	bool cleanScreen = false;
};

using RoleOverrides = std::unordered_map<std::string, VideoSourceRole>;

/** Minimum normalized width/height of a valid video box (3% of canvas). */
inline constexpr double kMinVideoBox = 0.03;
/** Minimum normalized area for an explicit sub-frame gameplay box. */
inline constexpr double kMinSubScreenArea = 0.25;
/** Full-canvas gameplay threshold: screens covering >= 96% in both axes omit `screen`. */
inline constexpr double kFullScreenSpan = 0.96;

/** Classify a video source given its OBS plugin id, display name, canvas rect, and optional user override. */
VideoSourceRole classifyVideoRole(const std::string &sourceId, const std::string &sourceName, const RectF &rect,
				  VideoSourceRole overrideRole);

/**
 * Resolve the active OBS scene's vertical clip layout using the ordered mode rules:
 *  1. 0 or >= 2 visible cams -> "fit"
 *  2. 1 visible cam + visible screen -> "crop" if cam area >= 0.55, else "stacked"
 *     (omitting `screen` when the primary screen covers >= 96% on both axes or < 25% area)
 *  3. 1 visible cam + no screen -> "crop" if cam area >= 0.35, else "fit"
 */
ResolvedSceneLayout resolveSceneLayout(const std::string &sceneName, int canvasWidth, int canvasHeight,
				       const std::vector<SceneVideoItem> &items, const RoleOverrides &overrides);

/** Serialize a PUT /v1/live/layout request body (safely UTF-8 JSON-escaped). */
std::string buildLayoutBody(const ResolvedSceneLayout &layout, bool streaming, const std::string &restreamKeyId);

/** Canonical change-detection fingerprint for deciding whether to push a new layout snapshot. */
std::string layoutSignature(const ResolvedSceneLayout &layout, bool streaming, const std::string &restreamKeyId);

/** Convert VideoSourceRole to/from persisted JSON strings ("auto", "cam", "screen", "ignore"). */
const char *roleToString(VideoSourceRole role);
VideoSourceRole roleFromString(const std::string &s);

/** Parse/serialize per-source role overrides stored in scene-roles.json. */
RoleOverrides parseRoleOverrides(const std::string &json);
std::string serializeRoleOverrides(const RoleOverrides &overrides);

} // namespace stormclip
