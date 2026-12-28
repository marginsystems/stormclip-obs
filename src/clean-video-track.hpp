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

// Each auxiliary video layer owns its own private scene, view and Enhanced RTMP video slot.

#pragma once

#include "preset.hpp"

#include <obs.h>

#include <atomic>
#include <string>

namespace stormclip {

class CleanVideoTrackController {
public:
	enum class Layer { Facecam = 1, Screen = 2 };
	explicit CleanVideoTrackController(Layer layer = Layer::Facecam) : layer_(layer) {}
	~CleanVideoTrackController();

	CleanVideoTrackController(const CleanVideoTrackController &) = delete;
	CleanVideoTrackController &operator=(const CleanVideoTrackController &) = delete;

	/**
	 * Attach a 1280x720 layer in a free slot. The screen scene must exclude the camera.
	 * Must be called on OBS's UI thread while `output` is created and not yet active
	 * (OBS_FRONTEND_EVENT_STREAMING_STARTING). On any failure, cleans up completely and returns
	 * false so Track 0 streaming starts normally.
	 */
	bool attachToStreamingOutput(obs_output_t *output, const std::string &camSourceName,
				     const EncoderChoice &encoderChoice, const std::string &excludeCamera = {});

	/** Swap the facecam source inside the private scene on scene switches without restarting the encoder. */
	void updateSource(const std::string &camSourceName);

	/** True when this layer is currently attached. */
	bool attached() const { return attached_; }

	/** True when this layer's bound OBS output is currently active. */
	bool outputActive() const;

	/** True once libobs confirmed the bound output started connecting ("starting" signal) or became active. */
	bool outputStartConfirmed() const;

	/** Name of the OBS source feeding this layer, or empty when detached. */
	const std::string &activeSourceName() const { return activeSourceName_; }

	/**
	 * Detach the layer and release encoder, auxiliary view, and private scene.
	 * No-op while the bound output or encoder is still active so an in-flight stream is never torn down.
	 */
	void detach();

	/**
	 * Update `output`'s primary Track 0 video encoder bitrate before OBS initializes it.
	 * No-op when `output` or its encoder is missing or already active.
	 */
	static bool applyMainEncoderBitrate(obs_output_t *output, int targetKbps);

private:
	const Layer layer_;
	size_t slot() const { return static_cast<size_t>(layer_); }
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
