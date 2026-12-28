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

#include "clean-video-track.hpp"

#include "clean-video.hpp"

#include <obs.hpp>
#include <plugin-support.h>

namespace stormclip {

namespace {

void applyLayerBounds(obs_sceneitem_t *item)
{
	if (!item)
		return;
	struct vec2 pos = {0.0f, 0.0f};
	struct vec2 bounds = {static_cast<float>(kCleanFacecamWidth), static_cast<float>(kCleanFacecamHeight)};
	obs_sceneitem_set_pos(item, &pos);
	obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
	obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
	obs_sceneitem_set_bounds(item, &bounds);
}

void putSetting(obs_data_t *data, const Setting &setting)
{
	switch (setting.type) {
	case Setting::Type::String:
		obs_data_set_string(data, setting.key.c_str(), setting.text.c_str());
		break;
	case Setting::Type::Int:
		obs_data_set_int(data, setting.key.c_str(), setting.number);
		break;
	case Setting::Type::Bool:
		obs_data_set_bool(data, setting.key.c_str(), setting.flag);
		break;
	}
}

} // namespace

CleanVideoTrackController::~CleanVideoTrackController()
{
	detach();
}

void CleanVideoTrackController::onOutputStartingSignal(void *data, calldata_t *)
{
	auto *self = static_cast<CleanVideoTrackController *>(data);
	if (self)
		self->outputStarting_.store(true, std::memory_order_release);
}

bool CleanVideoTrackController::outputActive() const
{
	if (!weakOutput_)
		return false;
	OBSOutputAutoRelease out = obs_weak_output_get_output(weakOutput_);
	return out && obs_output_active(out);
}

bool CleanVideoTrackController::outputStartConfirmed() const
{
	return outputStarting_.load(std::memory_order_acquire) || outputActive();
}

bool CleanVideoTrackController::attachToStreamingOutput(obs_output_t *output, const std::string &camSourceName,
							const EncoderChoice &encoderChoice,
							const std::string &excludeCamera)
{
	if (outputActive() || (encoder_ && obs_encoder_active(encoder_))) {
		obs_log(LOG_WARNING, "clean video track skipped: previous streaming output is still active");
		return false;
	}
	if (!output || camSourceName.empty() || encoderChoice.id.empty()) {
		detach();
		return false;
	}
	if (obs_output_active(output)) {
		obs_log(LOG_WARNING, "clean video track skipped: streaming output is already active");
		return false;
	}
	detach();
	if ((obs_output_get_flags(output) & OBS_OUTPUT_MULTI_TRACK_VIDEO) == 0) {
		obs_log(LOG_WARNING, "clean video track skipped: output does not support multitrack video");
		return false;
	}

	const bool screen = layer_ == Layer::Screen;
	if (obs_output_get_video_encoder2(output, slot()) ||
	    (screen && (camSourceName != kCleanScreenScene || !obs_output_get_video_encoder2(output, 1))))
		return false;
	OBSSourceAutoRelease camSrc = obs_get_source_by_name(camSourceName.c_str());
	if (screen && (!camSrc || !obs_scene_from_source(camSrc))) {
		obs_log(LOG_WARNING, "clean screen skipped: designated scene not found");
		return false;
	}
	if (!camSrc || (obs_source_get_output_flags(camSrc) & OBS_SOURCE_VIDEO) == 0) {
		obs_log(LOG_WARNING, "clean video track skipped: video source '%s' not found", camSourceName.c_str());
		return false;
	}

	if (screen) {
		// Reject accidental copies of the camera, including nested and hidden scene items.
		struct CameraCheck {
			const std::string &name;
			bool found;
		} check{excludeCamera, false};
		obs_source_enum_full_tree(
			camSrc,
			[](obs_source_t *, obs_source_t *child, void *data) {
				auto &camera = *static_cast<CameraCheck *>(data);
				const char *name = obs_source_get_name(child);
				if (name && camera.name == name)
					camera.found = true;
			},
			&check);
		if (excludeCamera.empty() || excludeCamera == camSourceName || check.found) {
			obs_log(LOG_WARNING, "clean screen skipped: remove the facecam from the dedicated scene");
			return false;
		}
	}
	struct obs_video_info mainOvi = {};
	if (!obs_get_video_info(&mainOvi) || mainOvi.fps_num == 0 || mainOvi.fps_den == 0) {
		obs_log(LOG_WARNING, "clean video track skipped: could not read OBS video info");
		return false;
	}

	struct obs_video_info camOvi = mainOvi;
	camOvi.base_width = static_cast<uint32_t>(kCleanFacecamWidth);
	camOvi.base_height = static_cast<uint32_t>(kCleanFacecamHeight);
	camOvi.output_width = static_cast<uint32_t>(kCleanFacecamWidth);
	camOvi.output_height = static_cast<uint32_t>(kCleanFacecamHeight);
	camOvi.scale_type = OBS_SCALE_BICUBIC;

	scene_ = obs_scene_create_private(screen ? "clipswarm_clean_screen" : "stormclip_clean_facecam");
	if (!scene_) {
		detach();
		return false;
	}
	item_ = obs_scene_add(scene_, camSrc);
	if (!item_) {
		detach();
		return false;
	}
	applyLayerBounds(item_);

	view_ = obs_view_create();
	if (!view_) {
		detach();
		return false;
	}
	obs_view_set_source(view_, 0, obs_scene_get_source(scene_));

	video_t *camVideo = obs_view_add2(view_, &camOvi);
	if (!camVideo) {
		obs_log(LOG_WARNING, "clean video track failed: obs_view_add2 returned null");
		detach();
		return false;
	}

	Preset facecamPreset;
	facecamPreset.videoKbps = screen ? kCleanScreenKbps : kCleanFacecamKbps;
	facecamPreset.keyframeSec = 2;
	facecamPreset.maxHeight = kCleanFacecamHeight;

	OBSDataAutoRelease settings = obs_data_create();
	if (!settings) {
		detach();
		return false;
	}
	for (const Setting &s : encoderSettings(encoderChoice.id, facecamPreset))
		putSetting(settings, s);

	encoder_ = obs_video_encoder_create(encoderChoice.id.c_str(),
					    screen ? "clipswarm_screen_encoder" : "stormclip_facecam_encoder", settings,
					    nullptr);
	if (!encoder_) {
		obs_log(LOG_WARNING, "clean video track failed: could not create encoder '%s'",
			encoderChoice.id.c_str());
		detach();
		return false;
	}

	obs_encoder_set_video(encoder_, camVideo);
	obs_output_set_video_encoder2(output, encoder_, slot());
	if (obs_output_get_video_encoder2(output, slot()) != encoder_) {
		obs_log(LOG_WARNING, "clean video track failed: output rejected video encoder slot %zu", slot());
		detach();
		return false;
	}

	weakOutput_ = obs_output_get_weak_output(output);
	outputStarting_.store(false, std::memory_order_release);
	if (signal_handler_t *sh = obs_output_get_signal_handler(output)) {
		signal_handler_connect(sh, "starting", onOutputStartingSignal, this);
		startingSignalConnected_ = true;
	}
	activeSourceName_ = camSourceName;
	attached_ = true;
	obs_log(LOG_INFO, "clean %s layer attached on Track %zu (%dx%d @ %d kbps via %s, source '%s')",
		screen ? "screen" : "facecam", slot(), kCleanFacecamWidth, kCleanFacecamHeight, facecamPreset.videoKbps,
		encoderChoice.id.c_str(), camSourceName.c_str());
	return true;
}

void CleanVideoTrackController::updateSource(const std::string &camSourceName)
{
	if (layer_ == Layer::Screen || !attached_ || !scene_ || camSourceName.empty() ||
	    camSourceName == activeSourceName_)
		return;
	OBSSourceAutoRelease nextSrc = obs_get_source_by_name(camSourceName.c_str());
	if (!nextSrc || (obs_source_get_output_flags(nextSrc) & OBS_SOURCE_VIDEO) == 0)
		return;

	obs_sceneitem_t *nextItem = obs_scene_add(scene_, nextSrc);
	if (!nextItem)
		return;
	applyLayerBounds(nextItem);
	if (item_)
		obs_sceneitem_remove(item_);
	item_ = nextItem;
	activeSourceName_ = camSourceName;
	obs_log(LOG_INFO, "clean facecam layer switched source to '%s'", camSourceName.c_str());
}

void CleanVideoTrackController::detach()
{
	if (weakOutput_) {
		OBSOutputAutoRelease out = obs_weak_output_get_output(weakOutput_);
		if (out && obs_output_active(out)) {
			obs_log(LOG_WARNING, "clean video track detach skipped: streaming output is still active");
			return;
		}
		if (encoder_ && obs_encoder_active(encoder_)) {
			obs_log(LOG_WARNING, "clean video track detach skipped: encoder is still active");
			return;
		}
		if (startingSignalConnected_ && out) {
			if (signal_handler_t *sh = obs_output_get_signal_handler(out))
				signal_handler_disconnect(sh, "starting", onOutputStartingSignal, this);
		}
		startingSignalConnected_ = false;
		outputStarting_.store(false, std::memory_order_release);
		if (out && obs_output_get_video_encoder2(out, slot()) == encoder_)
			obs_output_set_video_encoder2(out, nullptr, slot());
		obs_weak_output_release(weakOutput_);
		weakOutput_ = nullptr;
	} else if (encoder_ && obs_encoder_active(encoder_)) {
		obs_log(LOG_WARNING, "clean video track detach skipped: encoder is still active");
		return;
	}
	if (encoder_) {
		obs_encoder_release(encoder_);
		encoder_ = nullptr;
	}
	if (view_) {
		// obs_view_remove synchronizes under obs->video.mixes_mutex before freeing view_.
		obs_view_remove(view_);
		obs_view_set_source(view_, 0, nullptr);
		obs_view_destroy(view_);
		view_ = nullptr;
	}
	item_ = nullptr;
	if (scene_) {
		obs_scene_release(scene_);
		scene_ = nullptr;
	}
	activeSourceName_.clear();
	attached_ = false;
}

bool CleanVideoTrackController::applyMainEncoderBitrate(obs_output_t *output, int targetKbps)
{
	if (!output || targetKbps <= 0)
		return false;
	obs_encoder_t *mainEnc = obs_output_get_video_encoder(output);
	if (!mainEnc || obs_encoder_active(mainEnc))
		return false;
	OBSDataAutoRelease settings = obs_encoder_get_settings(mainEnc);
	if (!settings)
		return false;
	const int currentKbps = static_cast<int>(obs_data_get_int(settings, "bitrate"));
	if (currentKbps != targetKbps) {
		obs_data_set_int(settings, "bitrate", targetKbps);
		obs_encoder_update(mainEnc, settings);
		obs_log(LOG_INFO, "main video encoder bitrate set to %d kbps (was %d kbps)", targetKbps, currentKbps);
	}
	return true;
}

} // namespace stormclip
