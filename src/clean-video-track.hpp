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

// OBS UI-thread controller for the dedicated Clean Facecam Video Track (Enhanced RTMP v2 Track 1).
// Creates a private GPU scene + auxiliary obs_view_t at 1280x720 and attaches a 1200 kbps H.264
// encoder onto OBS's active rtmp_output (slot 1) during OBS_FRONTEND_EVENT_STREAMING_STARTING.

#pragma once

#include "preset.hpp"

#include <obs.h>

#include <atomic>
#include <string>

namespace stormclip {

class CleanVideoTrackController {
public:
	CleanVideoTrackController() = default;
	~CleanVideoTrackController();

	CleanVideoTrackController(const CleanVideoTrackController &) = delete;
	CleanVideoTrackController &operator=(const CleanVideoTrackController &) = delete;

	/**
	 * Attach a dedicated 1280x720 clean facecam encoder to `output` at video encoder index 1.
	 * Must be called on OBS's UI thread while `output` is created and not yet active
	 * (OBS_FRONTEND_EVENT_STREAMING_STARTING). On any failure, cleans up completely and returns
	 * false so Track 0 streaming starts normally.
	 */
	bool attachToStreamingOutput(obs_output_t *output, const std::string &camSourceName,
				     const EncoderChoice &encoderChoice);

	/** Swap the facecam source inside the private scene on scene switches without restarting the encoder. */
	void updateSource(const std::string &camSourceName);

	/** True when Track 1 is currently attached. */
	bool attached() const { return attached_; }

	/** True when Track 1's bound OBS output is currently active. */
	bool outputActive() const;

	/** True once libobs confirmed the bound output started connecting ("starting" signal) or became active. */
	bool outputStartConfirmed() const;

	/** Name of the OBS facecam source currently feeding Track 1, or empty when detached. */
	const std::string &activeSourceName() const { return activeSourceName_; }

	/**
	 * Detach Track 1 and release encoder, auxiliary view, and private scene.
	 * No-op while the bound output or encoder is still active so an in-flight stream is never torn down.
	 */
	void detach();

	/**
	 * Update `output`'s primary Track 0 video encoder bitrate before OBS initializes it.
	 * No-op when `output` or its encoder is missing or already active.
	 */
	static bool applyMainEncoderBitrate(obs_output_t *output, int targetKbps);

private:
	static void onOutputStartingSignal(void *data, calldata_t *cd);

	obs_view_t *view_ = nullptr;
	obs_scene_t *scene_ = nullptr;
	obs_sceneitem_t *item_ = nullptr;
	obs_encoder_t *encoder_ = nullptr;
	obs_weak_output_t *weakOutput_ = nullptr;
	std::string activeSourceName_;
	bool attached_ = false;
	bool startingSignalConnected_ = false;
	std::atomic<bool> outputStarting_{false};
};

} // namespace stormclip
