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

#include "api-model.hpp"

#include <graphics/matrix4.h>
#include <obs.hpp>
#include <obs-frontend-api.h>
#include <obs-module.h>
#include <util/config-file.h>
#include <util/dstr.h>
#include <util/platform.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <unordered_set>
#include <vector>

namespace stormclip {

const char *const kProfileName = "StormClip";

namespace {

const char *const kEncoderFile = "streamEncoder.json";

bool supportsCbr(const char *id)
{
	OBSDataAutoRelease defaults = obs_encoder_defaults(id);
	if (!defaults)
		return false;
	const char *rc = obs_data_get_string(defaults, "rate_control");
	return rc && astrcmpi(rc, "CBR") == 0;
}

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
		if (needsCbrCapabilityCheck(id) && !supportsCbr(id))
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

std::string currentProfileDir()
{
	char *dir = obs_frontend_get_current_profile_path();
	std::string path = dir ? dir : "";
	bfree(dir);
	return path;
}

std::string encoderFilePath()
{
	std::string path = currentProfileDir();
	if (!path.empty())
		path += std::string("/") + kEncoderFile;
	return path;
}

bool outputRunning(obs_output_t *raw)
{
	OBSOutputAutoRelease out = raw;
	if (!out)
		return false;
	return obs_output_active(out) || obs_output_get_active_delay(out) > 0;
}

bool busy()
{
	return obs_frontend_streaming_active() || obs_frontend_recording_active() ||
	       obs_frontend_replay_buffer_active() || obs_frontend_virtualcam_active() || obs_video_active() ||
	       outputRunning(obs_frontend_get_streaming_output()) ||
	       outputRunning(obs_frontend_get_recording_output()) ||
	       outputRunning(obs_frontend_get_replay_buffer_output());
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

bool hasNonEmptyString(obs_data_t *data, const char *key)
{
	const char *val = obs_data_get_string(data, key);
	return val && *val != '\0';
}

bool hasConflictingOverride(const std::string &encoderId, obs_data_t *data)
{
	if (encoderId == "obs_nvenc_h264_tex" || encoderId == "ffmpeg_nvenc") {
		const char *tune = obs_data_get_string(data, "tune");
		// NVENC's UHQ tune forces at least 4 B-frames inside obs-nvenc.
		if (tune && astrcmpi(tune, "uhq") == 0)
			return true;
		if (hasNonEmptyString(data, "opts") || hasNonEmptyString(data, "ffmpeg_opts"))
			return true;
	} else if (encoderId == "h264_texture_amf" || encoderId == "ffmpeg_vaapi_tex" ||
		   encoderId == "ffmpeg_openh264") {
		if (hasNonEmptyString(data, "ffmpeg_opts"))
			return true;
	} else if (encoderId == "obs_qsv11_v2") {
		// obs-qsv11 lets a leftover "bf" user value override "bframes".
		if (obs_data_has_user_value(data, "bf") && obs_data_get_int(data, "bf") != 0)
			return true;
	} else if (encoderId == "obs_x264") {
		if (obs_data_get_bool(data, "use_bufsize") || hasNonEmptyString(data, "x264opts"))
			return true;
	}
	return false;
}

void clearConflictingOverrides(const std::string &encoderId, obs_data_t *data)
{
	if (encoderId == "obs_nvenc_h264_tex" || encoderId == "ffmpeg_nvenc") {
		const char *tune = obs_data_get_string(data, "tune");
		if (tune && astrcmpi(tune, "uhq") == 0)
			obs_data_set_string(data, "tune", "hq");
		obs_data_erase(data, "opts");
		obs_data_erase(data, "ffmpeg_opts");
	} else if (encoderId == "h264_texture_amf" || encoderId == "ffmpeg_vaapi_tex" ||
		   encoderId == "ffmpeg_openh264") {
		obs_data_erase(data, "ffmpeg_opts");
	} else if (encoderId == "obs_qsv11_v2") {
		obs_data_erase(data, "bf");
	} else if (encoderId == "obs_x264") {
		obs_data_set_bool(data, "use_bufsize", false);
		obs_data_erase(data, "x264opts");
	} else if (encoderId.rfind("com.apple.videotoolbox.videoencoder", 0) == 0) {
		obs_data_erase(data, "limit_bitrate");
	}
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
 * Pick another profile to bounce through so OBS reloads StormClip's encoder settings without popping
 * up OBS's audio-restart modal (triggered when Audio SampleRate or ChannelSetup differs) and without
 * triggering OAuth network reloads when an unauthenticated profile is available.
 */
std::string pickReloadProfile(config_t *currentConfig, const std::string &currentDir,
			      const std::vector<std::string> &names, const std::string &preferred)
{
	const uint64_t curRateRaw = config_get_uint(currentConfig, "Audio", "SampleRate");
	const uint64_t curRate = curRateRaw != 0 ? curRateRaw : 48000;
	const char *curChRaw = config_get_string(currentConfig, "Audio", "ChannelSetup");
	const std::string curChannels = (curChRaw && *curChRaw) ? curChRaw : "Stereo";

	std::string bestNoAuth;
	std::string bestWithAuth;
	bool preferredSafe = false;
	bool preferredNoAuth = false;

	std::error_code ec;
	const std::filesystem::path profilesDir = std::filesystem::u8path(currentDir).parent_path();
	if (profilesDir.empty() || !std::filesystem::exists(profilesDir, ec))
		return "";

	for (const auto &entry : std::filesystem::directory_iterator(profilesDir, ec)) {
		if (!entry.is_directory(ec))
			continue;
		const std::filesystem::path iniPath = entry.path() / "basic.ini";
		config_t *cfg = nullptr;
		if (config_open(&cfg, iniPath.u8string().c_str(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS || !cfg)
			continue;

		const char *nameRaw = config_get_string(cfg, "General", "Name");
		const std::string name = (nameRaw && *nameRaw) ? nameRaw : entry.path().filename().u8string();
		const uint64_t rateRaw = config_get_uint(cfg, "Audio", "SampleRate");
		const uint64_t rate = rateRaw != 0 ? rateRaw : 48000;
		const char *chRaw = config_get_string(cfg, "Audio", "ChannelSetup");
		const std::string channels = (chRaw && *chRaw) ? chRaw : "Stereo";
		const char *authRaw = config_get_string(cfg, "Auth", "Type");
		const bool hasAuth = authRaw && *authRaw != '\0';
		config_close(cfg);

		if (name == kProfileName || std::find(names.begin(), names.end(), name) == names.end())
			continue;
		// Match OBSBasic::GetRestartRequirements in both directions (including OBS defaults 48000 / Stereo).
		if (curRate != rate || curChannels != channels)
			continue;

		if (name == preferred) {
			preferredSafe = true;
			preferredNoAuth = !hasAuth;
		}
		if (!hasAuth && bestNoAuth.empty())
			bestNoAuth = name;
		else if (hasAuth && bestWithAuth.empty())
			bestWithAuth = name;
	}

	if (preferredSafe && preferredNoAuth)
		return preferred;
	if (!bestNoAuth.empty())
		return bestNoAuth;
	if (preferredSafe)
		return preferred;
	return bestWithAuth;
}

/**
 * A step failed after OBS was moved to the StormClip profile. OBS goes back to the profile that was in
 * use, so a failure never leaves the streamer on a profile that holds only part of the preset; what was
 * written of it stays in the StormClip profile, and the next press writes all of it again.
 */
Applied backOut(Applied result)
{
	// With no other profile to go back to, the press was made on the StormClip profile itself:
	// make sure we are not left stranded on the temporary reload profile, then report partial state.
	if (result.previousProfile.empty()) {
		if (currentProfile() != kProfileName)
			obs_frontend_set_current_profile(kProfileName);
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
	const Preset preset = activePreset();
	Current current;
	current.profile = currentProfile();
	current.encoder = pickEncoder(h264Encoders());
	current.busy = busy();

	config_t *config = obs_frontend_get_profile_config();
	if (!config || current.encoder.id.empty() || !advancedMode(config) ||
	    streamEncoder(config) != current.encoder.id)
		return current;
	if (config_get_bool(config, "Stream1", "EnableMultitrackVideo"))
		return current;
	if (config_get_int(config, "AdvOut", "RescaleFilter") != 0 || config_get_bool(config, "AdvOut", "Rescale"))
		return current;
	if (static_cast<int>(config_get_uint(config, "Video", "OutputCY")) > preset.maxHeight)
		return current;
	if (static_cast<int>(config_get_uint(config, "AdvOut", streamTrackBitrate(config).c_str())) != preset.audioKbps)
		return current;

	const std::string path = encoderFilePath();
	// Read streamEncoder.json directly (matching OBS's AdvancedOutput, which does not fall back to .bak).
	OBSDataAutoRelease data = path.empty() ? nullptr : obs_data_create_from_json_file(path.c_str());
	if (!data || hasConflictingOverride(current.encoder.id, data))
		return current;
	const std::vector<Setting> wanted = encoderSettings(current.encoder.id, preset);
	current.matches =
		std::all_of(wanted.begin(), wanted.end(), [&](const Setting &setting) { return holds(data, setting); });
	return current;
}

Applied applyPreset()
{
	const Preset preset = activePreset();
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
		if (std::find(names.begin(), names.end(), kProfileName) != names.end()) {
			result.reusedExisting = true;
			obs_frontend_set_current_profile(kProfileName);
		} else {
			obs_frontend_duplicate_profile(kProfileName);
		}
		if (currentProfile() != kProfileName)
			return backOut(result);
	}

	config_t *config = obs_frontend_get_profile_config();
	const std::string dir = currentProfileDir();
	const std::string path = encoderFilePath();
	if (!config || dir.empty() || path.empty())
		return backOut(result);

	// The streamer's other choices for this encoder stay; overrides that defeat the preset are cleared.
	OBSDataAutoRelease data;
	if (advancedMode(config) && streamEncoder(config) == encoder.id)
		data = obs_data_create_from_json_file(path.c_str());
	if (!data)
		data = obs_data_create();
	clearConflictingOverrides(encoder.id, data);
	for (const Setting &setting : encoderSettings(encoder.id, preset))
		put(data, setting);
	if (!obs_data_save_json_safe(data, path.c_str(), "tmp", "bak"))
		return backOut(result);

	config_set_string(config, "Output", "Mode", "Advanced");
	config_set_string(config, "AdvOut", "Encoder", encoder.id.c_str());
	config_set_bool(config, "Stream1", "EnableMultitrackVideo", false);
	config_set_int(config, "AdvOut", "RescaleFilter", 0);
	config_set_bool(config, "AdvOut", "Rescale", false);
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
	// leaves the profile through a compatible second profile and comes back.
	const std::string other = pickReloadProfile(config, dir, names, result.previousProfile);
	if (other.empty()) {
		result.outcome = Outcome::AppliedAfterRestart;
		return result;
	}
	obs_frontend_set_current_profile(other.c_str());
	if (currentProfile() != other) {
		if (currentProfile() != kProfileName)
			return backOut(result);
		result.outcome = Outcome::AppliedAfterRestart;
		return result;
	}
	obs_frontend_set_current_profile(kProfileName);
	if (currentProfile() != kProfileName)
		return backOut(result);
	result.outcome = Outcome::Applied;
	return result;
}

CurrentService readCurrentService()
{
	CurrentService out;
	obs_service_t *svc = obs_frontend_get_streaming_service();
	if (!svc)
		return out;
	const char *type = obs_service_get_type(svc);
	if (type)
		out.type = type;
	OBSDataAutoRelease settings = obs_service_get_settings(svc);
	if (!settings)
		return out;
	const char *server = obs_data_get_string(settings, "server");
	if (server)
		out.server = server;
	const char *key = obs_data_get_string(settings, "key");
	if (key && *key) {
		out.hasKey = true;
		out.keyId = extractRestreamKeyId(key);
	}
	return out;
}

ServiceOutcome applyRestreamService(const std::string &serverUrl, const std::string &streamKey)
{
	if (!isValidRtmpUrl(serverUrl))
		return ServiceOutcome::InvalidInput;
	if (!streamKey.empty() && extractRestreamKeyId(streamKey).empty())
		return ServiceOutcome::InvalidInput;
	if (busy())
		return ServiceOutcome::Busy;

	const std::string before = currentProfile();
	bool switched = false;
	if (before != kProfileName) {
		const std::vector<std::string> names = profiles();
		if (std::find(names.begin(), names.end(), kProfileName) != names.end())
			obs_frontend_set_current_profile(kProfileName);
		else
			obs_frontend_duplicate_profile(kProfileName);
		if (currentProfile() != kProfileName) {
			if (!before.empty() && currentProfile() != before)
				obs_frontend_set_current_profile(before.c_str());
			return ServiceOutcome::Failed;
		}
		switched = true;
	}

	auto restoreOnFailure = [&](ServiceOutcome code) {
		if (switched && !before.empty() && currentProfile() != before)
			obs_frontend_set_current_profile(before.c_str());
		return code;
	};

	std::string keyToWrite = streamKey;
	if (keyToWrite.empty()) {
		obs_service_t *existing = obs_frontend_get_streaming_service();
		OBSDataAutoRelease existingSettings = existing ? obs_service_get_settings(existing) : nullptr;
		const char *existingKey = existingSettings ? obs_data_get_string(existingSettings, "key") : nullptr;
		if (!existingKey || extractRestreamKeyId(existingKey).empty())
			return restoreOnFailure(ServiceOutcome::InvalidInput);
		keyToWrite = existingKey;
	}

	OBSDataAutoRelease settings = obs_data_create();
	if (!settings)
		return restoreOnFailure(ServiceOutcome::Failed);
	obs_data_set_string(settings, "server", serverUrl.c_str());
	obs_data_set_string(settings, "key", keyToWrite.c_str());

	OBSServiceAutoRelease service = obs_service_create("rtmp_custom", "default_service", settings, nullptr);
	if (!service)
		return restoreOnFailure(ServiceOutcome::Failed);

	obs_frontend_set_streaming_service(service);
	obs_frontend_save_streaming_service();
	return ServiceOutcome::Applied;
}

CleanAudioState readCleanAudio()
{
	CleanAudioState state;
	state.busy = busy();
	state.onStormClipProfile = (currentProfile() == kProfileName);
	if (!state.onStormClipProfile)
		return state;

	config_t *config = obs_frontend_get_profile_config();
	config_t *userCfg = obs_frontend_get_user_config();
	if (!config)
		return state;

	const bool customVod = userCfg && config_get_bool(userCfg, "General", "EnableCustomServerVodTrack");
	if (advancedMode(config)) {
		state.streamTrack =
			normalizeTrackIndex(static_cast<int>(config_get_int(config, "AdvOut", "TrackIndex")));
		const int rawVod = static_cast<int>(config_get_int(config, "AdvOut", "VodTrackIndex"));
		const bool vodOn = config_get_bool(config, "AdvOut", "VodTrackEnabled");
		state.cleanTrack = pickCleanTrackIndex(state.streamTrack, rawVod);
		const int configuredKbps =
			static_cast<int>(config_get_uint(config, "AdvOut", trackBitrateKey(state.cleanTrack).c_str()));
		state.cleanKbps = configuredKbps > 0 ? configuredKbps : kCleanAudioKbps;
		state.enabled = customVod && vodOn && rawVod >= kMinAudioTrack && rawVod <= kMaxAudioTrack &&
				rawVod != state.streamTrack;
	} else {
		state.streamTrack = 1;
		state.cleanTrack = 2;
		// In Simple mode, OBS encodes audioArchive at SimpleOutput/ABitrate (default 160 kbps).
		const int simpleKbps = static_cast<int>(config_get_uint(config, "SimpleOutput", "ABitrate"));
		state.cleanKbps = simpleKbps > 0 ? simpleKbps : Preset().audioKbps;
		state.enabled = customVod && config_get_bool(config, "SimpleOutput", "VodTrackEnabled");
	}

	struct EnumCtx {
		int streamTrack = 1;
		int cleanTrack = 2;
		std::unordered_set<std::string> seen;
		std::vector<AudioSourceEntry> *out = nullptr;
	};
	EnumCtx ctx{state.streamTrack, state.cleanTrack, {}, &state.sources};
	obs_enum_sources(
		[](void *param, obs_source_t *source) -> bool {
			auto *c = static_cast<EnumCtx *>(param);
			if (!source || obs_source_get_type(source) != OBS_SOURCE_TYPE_INPUT)
				return true;
			if ((obs_source_get_output_flags(source) & OBS_SOURCE_AUDIO) == 0)
				return true;
			const char *nameRaw = obs_source_get_name(source);
			if (!nameRaw || !*nameRaw)
				return true;
			std::string name(nameRaw);
			if (!c->seen.insert(name).second)
				return true;
			const uint32_t mixers = obs_source_get_audio_mixers(source);
			AudioSourceEntry entry;
			entry.name = std::move(name);
			entry.mixers = mixers;
			entry.onStreamTrack = isTrackRouted(mixers, c->streamTrack);
			entry.excludedFromClips = !isTrackRouted(mixers, c->cleanTrack);
			entry.likelyMusic = isLikelyMusicSourceName(entry.name);
			c->out->push_back(std::move(entry));
			return true;
		},
		&ctx);
	sortAudioSources(state.sources);
	return state;
}

CleanAudioResult setCleanAudioEnabled(bool enable)
{
	CleanAudioResult result;
	if (busy()) {
		result.outcome = CleanAudioOutcome::Busy;
		return result;
	}

	const std::string before = currentProfile();
	const std::vector<std::string> names = profiles();
	if (before != kProfileName) {
		result.previousProfile = before;
		if (std::find(names.begin(), names.end(), kProfileName) != names.end()) {
			result.reusedExisting = true;
			obs_frontend_set_current_profile(kProfileName);
		} else {
			obs_frontend_duplicate_profile(kProfileName);
		}
		if (currentProfile() != kProfileName) {
			if (!result.previousProfile.empty() && currentProfile() != result.previousProfile)
				obs_frontend_set_current_profile(result.previousProfile.c_str());
			result.outcome = CleanAudioOutcome::Failed;
			return result;
		}
	}

	auto backOutClean = [&](CleanAudioResult r) {
		if (r.previousProfile.empty()) {
			if (currentProfile() != kProfileName)
				obs_frontend_set_current_profile(kProfileName);
			r.outcome = CleanAudioOutcome::FailedInPlace;
			return r;
		}
		r.outcome = CleanAudioOutcome::Failed;
		if (currentProfile() != r.previousProfile)
			obs_frontend_set_current_profile(r.previousProfile.c_str());
		return r;
	};

	config_t *config = obs_frontend_get_profile_config();
	config_t *userCfg = obs_frontend_get_user_config();
	const std::string dir = currentProfileDir();
	if (!config || dir.empty() || (enable && !userCfg))
		return backOutClean(result);

	if (enable) {
		config_set_bool(userCfg, "General", "EnableCustomServerVodTrack", true);
		if (config_save_safe(userCfg, "tmp", nullptr) != CONFIG_SUCCESS)
			return backOutClean(result);

		const bool adv = advancedMode(config);
		if (adv) {
			const int streamTrack =
				normalizeTrackIndex(static_cast<int>(config_get_int(config, "AdvOut", "TrackIndex")));
			const int existingVod = static_cast<int>(config_get_int(config, "AdvOut", "VodTrackIndex"));
			const int cleanTrack = pickCleanTrackIndex(streamTrack, existingVod);

			config_set_bool(config, "AdvOut", "VodTrackEnabled", true);
			config_set_int(config, "AdvOut", "VodTrackIndex", cleanTrack);
			config_set_uint(config, "AdvOut", trackBitrateKey(cleanTrack).c_str(),
					static_cast<uint64_t>(kCleanAudioKbps));
		} else {
			// Simple mode always encodes the VOD track on Track 2 at SimpleOutput/ABitrate; do not write AdvOut keys.
			config_set_bool(config, "SimpleOutput", "VodTrackEnabled", true);
		}
	} else {
		config_set_bool(config, "SimpleOutput", "VodTrackEnabled", false);
		config_set_bool(config, "AdvOut", "VodTrackEnabled", false);
	}

	if (config_save_safe(config, "tmp", nullptr) != CONFIG_SUCCESS)
		return backOutClean(result);

	const std::string other = pickReloadProfile(config, dir, names, result.previousProfile);
	if (other.empty()) {
		result.outcome = CleanAudioOutcome::AppliedAfterRestart;
		return result;
	}
	obs_frontend_set_current_profile(other.c_str());
	if (currentProfile() != other) {
		if (currentProfile() != kProfileName)
			return backOutClean(result);
		result.outcome = CleanAudioOutcome::AppliedAfterRestart;
		return result;
	}
	obs_frontend_set_current_profile(kProfileName);
	if (currentProfile() != kProfileName)
		return backOutClean(result);
	result.outcome = CleanAudioOutcome::Applied;
	return result;
}

bool setAudioSourceExcludedFromClips(const std::string &sourceName, int streamTrack, int cleanTrack, bool excluded)
{
	if (sourceName.empty())
		return false;
	if (streamTrack < kMinAudioTrack || streamTrack > kMaxAudioTrack || cleanTrack < kMinAudioTrack ||
	    cleanTrack > kMaxAudioTrack || cleanTrack == streamTrack)
		return false;
	OBSSourceAutoRelease src = obs_get_source_by_name(sourceName.c_str());
	if (!src)
		return false;
	const uint32_t current = obs_source_get_audio_mixers(src);
	const uint32_t next = setTrackRouted(current, cleanTrack, !excluded);
	if (next != current) {
		obs_source_set_audio_mixers(src, next);
		obs_frontend_save();
	}
	return true;
}

namespace {

constexpr int kMaxSceneDepth = 8;
const char *const kSceneRolesFile = "scene-roles.json";
const char *const kCleanVideoFile = "clean-video.json";

Mat4 toMat4(const struct matrix4 &m)
{
	Mat4 out;
	out.m[0] = {m.x.x, m.x.y, m.x.z, m.x.w};
	out.m[1] = {m.y.x, m.y.y, m.y.z, m.y.w};
	out.m[2] = {m.z.x, m.z.y, m.z.z, m.z.w};
	out.m[3] = {m.t.x, m.t.y, m.t.z, m.t.w};
	return out;
}

bool isKeyingFilterId(const char *id)
{
	if (!id || !*id)
		return false;
	return std::strcmp(id, "chroma_key_filter") == 0 || std::strcmp(id, "chroma_key_filter_v2") == 0 ||
	       std::strcmp(id, "color_key_filter") == 0 || std::strcmp(id, "color_key_filter_v2") == 0 ||
	       std::strcmp(id, "luma_key_filter") == 0 || std::strcmp(id, "nv_background_removal") == 0 ||
	       std::strcmp(id, "background_removal") == 0 || std::strcmp(id, "mask_filter") == 0 ||
	       std::strcmp(id, "mask_filter_v2") == 0;
}

bool sourceHasKeyingFilter(obs_source_t *source)
{
	bool found = false;
	obs_source_enum_filters(
		source,
		[](obs_source_t *, obs_source_t *filter, void *param) {
			auto *hit = static_cast<bool *>(param);
			if (*hit || !filter || !obs_source_enabled(filter))
				return;
			if (isKeyingFilterId(obs_source_get_id(filter)))
				*hit = true;
		},
		&found);
	return found;
}

bool hasBoundsCrop(const struct obs_transform_info &info)
{
	return info.crop_to_bounds &&
	       (info.bounds_type == OBS_BOUNDS_SCALE_OUTER || info.bounds_type == OBS_BOUNDS_SCALE_TO_HEIGHT ||
		info.bounds_type == OBS_BOUNDS_SCALE_TO_WIDTH);
}

struct SceneWalkCtx {
	Mat4 parentTransform;
	int canvasWidth = 0;
	int canvasHeight = 0;
	int depth = 0;
	int *nextZ = nullptr;
	std::unordered_set<const obs_source_t *> *ancestors = nullptr;
	std::vector<SceneVideoItem> *out = nullptr;
};

bool walkSceneItem(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *ctx = static_cast<SceneWalkCtx *>(param);
	if (!item || !ctx || !obs_sceneitem_visible(item))
		return true;

	obs_source_t *src = obs_sceneitem_get_source(item);
	if (!src)
		return true;

	struct matrix4 drawM;
	obs_sceneitem_get_draw_transform(item, &drawM);
	const Mat4 combinedDraw = multiplyMat4(toMat4(drawM), ctx->parentTransform);

	if (obs_sceneitem_is_group(item)) {
		if (ctx->depth < kMaxSceneDepth) {
			SceneWalkCtx child = *ctx;
			child.parentTransform = combinedDraw;
			child.depth = ctx->depth + 1;
			obs_sceneitem_group_enum_items(item, walkSceneItem, &child);
		}
		return true;
	}

	if (obs_source_get_type(src) == OBS_SOURCE_TYPE_SCENE) {
		if (ctx->depth < kMaxSceneDepth && ctx->ancestors->insert(src).second) {
			if (obs_scene_t *nested = obs_scene_from_source(src)) {
				SceneWalkCtx child = *ctx;
				child.parentTransform = combinedDraw;
				child.depth = ctx->depth + 1;
				obs_scene_enum_items(nested, walkSceneItem, &child);
			}
			ctx->ancestors->erase(src);
		}
		return true;
	}

	if ((obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO) == 0)
		return true;

	const uint32_t rawW = obs_source_get_width(src);
	const uint32_t rawH = obs_source_get_height(src);
	if (rawW == 0 || rawH == 0)
		return true;

	struct obs_sceneitem_crop crop = {};
	obs_sceneitem_get_crop(item, &crop);
	const uint32_t cropX = static_cast<uint32_t>(std::max(0, crop.left) + std::max(0, crop.right));
	const uint32_t cropY = static_cast<uint32_t>(std::max(0, crop.top) + std::max(0, crop.bottom));
	if (cropX >= rawW || cropY >= rawH)
		return true;

	struct obs_transform_info info = {};
	obs_sceneitem_get_info2(item, &info);
	std::optional<Mat4> clipBox;
	if (hasBoundsCrop(info)) {
		struct matrix4 boxM;
		obs_sceneitem_get_box_transform(item, &boxM);
		clipBox = multiplyMat4(toMat4(boxM), ctx->parentTransform);
	}

	const auto rect = computeItemCanvasRect(combinedDraw, static_cast<double>(rawW - cropX),
						static_cast<double>(rawH - cropY), clipBox, ctx->canvasWidth,
						ctx->canvasHeight);
	if (!rect.has_value())
		return true;

	const char *nameRaw = obs_source_get_name(src);
	const char *idRaw = obs_source_get_id(src);
	if (!nameRaw || !*nameRaw)
		return true;

	SceneVideoItem entry;
	entry.name = nameRaw;
	entry.sourceId = idRaw ? idRaw : "";
	entry.rect = *rect;
	entry.zOrder = (*ctx->nextZ)++;
	entry.chromaKeyed = sourceHasKeyingFilter(src);
	ctx->out->push_back(std::move(entry));
	return true;
}

} // namespace

ResolvedSceneLayout readCurrentSceneLayout(const RoleOverrides &overrides)
{
	struct obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi) || ovi.base_width == 0 || ovi.base_height == 0)
		return ResolvedSceneLayout{};

	OBSSourceAutoRelease sceneSrc = obs_frontend_get_current_scene();
	if (!sceneSrc)
		return ResolvedSceneLayout{};

	const char *sceneNameRaw = obs_source_get_name(sceneSrc);
	const std::string sceneName = sceneNameRaw ? sceneNameRaw : "";
	obs_scene_t *scene = obs_scene_from_source(sceneSrc);
	if (!scene) {
		ResolvedSceneLayout empty;
		empty.scene = sceneName;
		empty.canvasWidth = static_cast<int>(ovi.base_width);
		empty.canvasHeight = static_cast<int>(ovi.base_height);
		return empty;
	}

	int nextZ = 0;
	std::unordered_set<const obs_source_t *> ancestors;
	ancestors.insert(sceneSrc.Get());
	std::vector<SceneVideoItem> items;

	SceneWalkCtx ctx;
	ctx.canvasWidth = static_cast<int>(ovi.base_width);
	ctx.canvasHeight = static_cast<int>(ovi.base_height);
	ctx.nextZ = &nextZ;
	ctx.ancestors = &ancestors;
	ctx.out = &items;
	obs_scene_enum_items(scene, walkSceneItem, &ctx);

	return resolveSceneLayout(sceneName, static_cast<int>(ovi.base_width), static_cast<int>(ovi.base_height), items,
				  overrides);
}

RoleOverrides loadSceneRoleOverrides()
{
	char *path = obs_module_config_path(kSceneRolesFile);
	if (!path)
		return RoleOverrides{};
	char *raw = os_quick_read_utf8_file(path);
	bfree(path);
	if (!raw)
		return RoleOverrides{};
	const RoleOverrides parsed = parseRoleOverrides(raw);
	bfree(raw);
	return parsed;
}

bool saveSceneRoleOverrides(const RoleOverrides &overrides)
{
	char *folder = obs_module_config_path("");
	if (!folder)
		return false;
	os_mkdirs(folder);
	bfree(folder);

	char *path = obs_module_config_path(kSceneRolesFile);
	if (!path)
		return false;
	const std::string json = serializeRoleOverrides(overrides);
	const bool ok = os_quick_write_utf8_file_safe(path, json.c_str(), json.size(), false, "tmp", nullptr);
	bfree(path);
	return ok;
}

bool loadCleanVideoEnabled()
{
	char *path = obs_module_config_path(kCleanVideoFile);
	if (!path)
		return false;
	char *raw = os_quick_read_utf8_file(path);
	bfree(path);
	if (!raw)
		return false;
	const bool enabled = parseCleanVideoConfig(raw);
	bfree(raw);
	return enabled;
}

bool saveCleanVideoEnabled(bool enabled)
{
	char *folder = obs_module_config_path("");
	if (!folder)
		return false;
	os_mkdirs(folder);
	bfree(folder);

	char *path = obs_module_config_path(kCleanVideoFile);
	if (!path)
		return false;
	const std::string json = serializeCleanVideoConfig(enabled);
	const bool ok = os_quick_write_utf8_file_safe(path, json.c_str(), json.size(), false, "tmp", nullptr);
	bfree(path);
	return ok;
}

Preset activePreset()
{
	Preset preset;
	preset.videoKbps = cleanVideoBitratePlan(loadCleanVideoEnabled()).mainKbps;
	return preset;
}

Applied setCleanVideoEnabled(bool enable)
{
	Applied result;
	if (busy()) {
		result.outcome = Outcome::Busy;
		return result;
	}
	const bool previous = loadCleanVideoEnabled();
	if (!saveCleanVideoEnabled(enable)) {
		result.outcome = Outcome::Failed;
		return result;
	}
	result = applyPreset();
	switch (result.outcome) {
	case Outcome::Applied:
	case Outcome::AppliedAfterRestart:
		break;
	case Outcome::Busy:
	case Outcome::NoEncoder:
	case Outcome::Failed:
	case Outcome::FailedInPlace:
		// Always roll back on non-applied outcomes (including FailedInPlace) so retrying repeats `enable`.
		saveCleanVideoEnabled(previous);
		break;
	}
	return result;
}

std::string findFallbackFacecamSourceName(const RoleOverrides &overrides)
{
	struct SearchCtx {
		const RoleOverrides *overrides = nullptr;
		std::string explicitCam;
		std::string autoCam;
	} ctx;
	ctx.overrides = &overrides;

	obs_enum_sources(
		[](void *param, obs_source_t *src) -> bool {
			auto *c = static_cast<SearchCtx *>(param);
			if (!src || obs_source_removed(src))
				return true;
			if (obs_source_get_type(src) == OBS_SOURCE_TYPE_SCENE || obs_source_is_group(src))
				return true;
			if ((obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO) == 0)
				return true;
			const char *nameRaw = obs_source_get_name(src);
			const char *idRaw = obs_source_get_id(src);
			if (!nameRaw || !*nameRaw)
				return true;
			const std::string name = nameRaw;
			const std::string id = idRaw ? idRaw : "";
			VideoSourceRole overrideRole = VideoSourceRole::Auto;
			const auto it = c->overrides->find(name);
			if (it != c->overrides->end())
				overrideRole = it->second;
			if (overrideRole == VideoSourceRole::Cam) {
				if (c->explicitCam.empty())
					c->explicitCam = name;
				return true;
			}
			if (overrideRole == VideoSourceRole::Auto && c->autoCam.empty()) {
				const RectF sampleCorner{0.7, 0.65, 0.25, 0.3};
				if (classifyVideoRole(id, name, sampleCorner, VideoSourceRole::Auto) ==
				    VideoSourceRole::Cam)
					c->autoCam = name;
			}
			return true;
		},
		&ctx);

	return !ctx.explicitCam.empty() ? ctx.explicitCam : ctx.autoCam;
}

} // namespace stormclip
