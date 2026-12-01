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

#include "setup.hpp"

#include <obs.hpp>
#include <obs-frontend-api.h>
#include <util/config-file.h>
#include <util/dstr.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace stormclip {

const char *const kProfileName = "StormClip";

namespace {

const char *const kEncoderFile = "streamEncoder.json";

std::vector<std::string> h264Encoders()
{
	std::vector<std::string> ids;
	const char *id = nullptr;
	for (size_t i = 0; obs_enum_encoder_types(i, &id); i++) {
		if (obs_get_encoder_type(id) != OBS_ENCODER_VIDEO)
			continue;
		const char *codec = obs_get_encoder_codec(id);
		if (!codec || strcmp(codec, "h264") != 0)
			continue;
		if (obs_get_encoder_caps(id) & (OBS_ENCODER_CAP_DEPRECATED | OBS_ENCODER_CAP_INTERNAL))
			continue;
		ids.emplace_back(id);
	}
	return ids;
}

std::string currentProfile()
{
	char *name = obs_frontend_get_current_profile();
	std::string result = name ? name : "";
	bfree(name);
	return result;
}

std::vector<std::string> profiles()
{
	std::vector<std::string> names;
	char **list = obs_frontend_get_profiles();
	for (char **name = list; name && *name; name++)
		names.emplace_back(*name);
	bfree(list);
	return names;
}

std::string encoderFilePath()
{
	char *dir = obs_frontend_get_current_profile_path();
	std::string path = dir ? dir : "";
	bfree(dir);
	if (!path.empty())
		path += std::string("/") + kEncoderFile;
	return path;
}

bool busy()
{
	return obs_frontend_streaming_active() || obs_frontend_recording_active() ||
	       obs_frontend_replay_buffer_active() || obs_frontend_virtualcam_active();
}

bool advancedMode(config_t *config)
{
	const char *mode = config_get_string(config, "Output", "Mode");
	return mode && astrcmpi(mode, "Advanced") == 0;
}

std::string streamEncoder(config_t *config)
{
	const char *id = config_get_string(config, "AdvOut", "Encoder");
	return id ? id : "";
}

/** The setting that holds the bitrate of the audio track the stream uses, "Track1Bitrate" to "Track6Bitrate". */
std::string streamTrackBitrate(config_t *config)
{
	int64_t track = config_get_int(config, "AdvOut", "TrackIndex");
	if (track < 1 || track > 6)
		track = 1;
	return "Track" + std::to_string(track) + "Bitrate";
}

/** A value the streamer or the preset wrote; one the file leaves out is the encoder's default, which is not the preset's. */
bool holds(obs_data_t *data, const Setting &setting)
{
	if (!obs_data_has_user_value(data, setting.key.c_str()))
		return false;
	switch (setting.type) {
	case Setting::Type::String:
		return astrcmpi(obs_data_get_string(data, setting.key.c_str()), setting.text.c_str()) == 0;
	case Setting::Type::Int:
		return obs_data_get_int(data, setting.key.c_str()) == setting.number;
	case Setting::Type::Bool:
		return obs_data_get_bool(data, setting.key.c_str()) == setting.flag;
	}
	return false;
}

void put(obs_data_t *data, const Setting &setting)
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

/**
 * A step failed after OBS was moved to the StormClip profile. OBS goes back to the profile that was in
 * use, so a failure never leaves the streamer on a profile that holds only part of the preset; what was
 * written of it stays in the StormClip profile, and the next press writes all of it again.
 */
Applied backOut(Applied result)
{
	// With no other profile to go back to, the press was made on the StormClip profile itself, and
	// there is nothing to undo it with: the dock says that it may be half set.
	if (result.previousProfile.empty()) {
		result.outcome = Outcome::FailedInPlace;
		return result;
	}
	result.outcome = Outcome::Failed;
	if (currentProfile() != result.previousProfile)
		obs_frontend_set_current_profile(result.previousProfile.c_str());
	return result;
}

} // namespace

Current readCurrent()
{
	const Preset preset;
	Current current;
	current.profile = currentProfile();
	current.encoder = pickEncoder(h264Encoders());
	current.busy = busy();

	config_t *config = obs_frontend_get_profile_config();
	if (!config || current.encoder.id.empty() || !advancedMode(config) ||
	    streamEncoder(config) != current.encoder.id)
		return current;
	if (static_cast<int>(config_get_uint(config, "Video", "OutputCY")) > preset.maxHeight)
		return current;
	if (static_cast<int>(config_get_uint(config, "AdvOut", streamTrackBitrate(config).c_str())) != preset.audioKbps)
		return current;

	const std::string path = encoderFilePath();
	OBSDataAutoRelease data = path.empty() ? nullptr : obs_data_create_from_json_file_safe(path.c_str(), "bak");
	if (!data)
		return current;
	const std::vector<Setting> wanted = encoderSettings(current.encoder.id, preset);
	current.matches =
		std::all_of(wanted.begin(), wanted.end(), [&](const Setting &setting) { return holds(data, setting); });
	return current;
}

Applied applyPreset()
{
	const Preset preset;
	Applied result;
	if (busy()) {
		result.outcome = Outcome::Busy;
		return result;
	}
	const EncoderChoice encoder = pickEncoder(h264Encoders());
	if (encoder.id.empty()) {
		result.outcome = Outcome::NoEncoder;
		return result;
	}

	const std::string before = currentProfile();
	const std::vector<std::string> names = profiles();
	if (before != kProfileName) {
		result.previousProfile = before;
		// A copy of the profile in use keeps where the stream goes, the audio setup and the rest of it.
		if (std::find(names.begin(), names.end(), kProfileName) != names.end())
			obs_frontend_set_current_profile(kProfileName);
		else
			obs_frontend_duplicate_profile(kProfileName);
		if (currentProfile() != kProfileName)
			return backOut(result);
	}

	config_t *config = obs_frontend_get_profile_config();
	const std::string path = encoderFilePath();
	if (!config || path.empty())
		return backOut(result);

	// The streamer's other choices for this encoder stay; another encoder's settings mean nothing to it.
	OBSDataAutoRelease data;
	if (advancedMode(config) && streamEncoder(config) == encoder.id)
		data = obs_data_create_from_json_file_safe(path.c_str(), "bak");
	if (!data)
		data = obs_data_create();
	for (const Setting &setting : encoderSettings(encoder.id, preset))
		put(data, setting);
	if (!obs_data_save_json_safe(data, path.c_str(), "tmp", "bak"))
		return backOut(result);

	config_set_string(config, "Output", "Mode", "Advanced");
	config_set_string(config, "AdvOut", "Encoder", encoder.id.c_str());
	config_set_uint(config, "AdvOut", streamTrackBitrate(config).c_str(), static_cast<uint64_t>(preset.audioKbps));
	const int width = static_cast<int>(config_get_uint(config, "Video", "OutputCX"));
	const int height = static_cast<int>(config_get_uint(config, "Video", "OutputCY"));
	const std::pair<int, int> output = fitOutput(width, height, preset.maxHeight);
	if (output.first != width || output.second != height) {
		config_set_uint(config, "Video", "OutputCX", static_cast<uint64_t>(output.first));
		config_set_uint(config, "Video", "OutputCY", static_cast<uint64_t>(output.second));
	}
	if (config_save_safe(config, "tmp", nullptr) != CONFIG_SUCCESS)
		return backOut(result);

	// OBS reads a profile's encoder when it switches to it, and has no call to read it again. So it
	// leaves the profile and comes back.
	std::string other = result.previousProfile;
	if (other.empty()) {
		const auto found = std::find_if(names.begin(), names.end(),
						[](const std::string &name) { return name != kProfileName; });
		if (found != names.end())
			other = *found;
	}
	if (other.empty()) {
		result.outcome = Outcome::AppliedAfterRestart;
		return result;
	}
	obs_frontend_set_current_profile(other.c_str());
	obs_frontend_set_current_profile(kProfileName);
	if (currentProfile() != kProfileName)
		return backOut(result);
	result.outcome = Outcome::Applied;
	return result;
}

} // namespace stormclip
