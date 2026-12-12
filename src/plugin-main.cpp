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

#include "dock.hpp"
#include "http.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <obs.hpp>
#include <plugin-support.h>
#include <util/platform.h>

#include <QDockWidget>
#include <QMainWindow>
#include <QPointer>

#include <unordered_set>
#include <vector>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

namespace {

const char *const kDockId = "stormclip-dock";
const char *const kClipHotkeyName = "stormclip.clip_last_minute";
const char *const kClipHotkeySaveKey = "stormclip_clip_last_minute_hotkey";

QPointer<stormclip::Dock> dock;
bool callbackRegistered = false;
bool saveCallbackRegistered = false;
bool sourceSignalsConnected = false;
std::vector<obs_weak_source_t *> watchedScenes;
std::vector<obs_weak_source_t *> watchedVideoSources;
std::vector<obs_weak_source_t *> watchedFilters;
bool frontendExited = false;
obs_hotkey_id clipHotkeyId = OBS_INVALID_HOTKEY_ID;

/**
 * OBS adds a plugin's dock hidden, to be found in its Docks menu. The first time this plugin runs it
 * puts the dock at the window's right side instead, so installing it is enough to see it. After that
 * the dock is wherever the person left it, closed included: OBS keeps that itself.
 */
void showOnce(bool offscreen)
{
	char *marker = obs_module_config_path("dock-shown");
	if (!marker)
		return;
	if (!os_file_exists(marker)) {
		if (auto *holder = qobject_cast<QDockWidget *>(dock->parentWidget())) {
			if (offscreen)
				holder->setAttribute(Qt::WA_DontShowOnScreen);
			holder->setFloating(false);
			holder->setVisible(true);
			obs_log(LOG_INFO, "first run: the dock is shown at the right side");
		}
		char *folder = obs_module_config_path("");
		if (folder)
			os_mkdirs(folder);
		bfree(folder);
		os_quick_write_utf8_file(marker, "1", 1, false);
	}
	bfree(marker);
}

void onClipHotkey(void *, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (!pressed || frontendExited || !dock)
		return;
	QMetaObject::invokeMethod(dock, "clipLastMinute", Qt::QueuedConnection);
}

void onSourceSignal(void *, calldata_t *cd)
{
	if (frontendExited || !dock || !cd)
		return;
	auto *src = static_cast<obs_source_t *>(calldata_ptr(cd, "source"));
	if (!src)
		return;
	const uint32_t flags = obs_source_get_output_flags(src);
	if ((flags & OBS_SOURCE_AUDIO) != 0)
		QMetaObject::invokeMethod(dock, "refreshCleanAudio", Qt::QueuedConnection);
	if ((flags & OBS_SOURCE_VIDEO) != 0)
		QMetaObject::invokeMethod(dock, "onSceneLayoutChanged", Qt::QueuedConnection);
}

void reattachSceneSignals();

void onSceneItemSignal(void *, calldata_t *)
{
	if (frontendExited || !dock)
		return;
	QMetaObject::invokeMethod(dock, "onSceneLayoutChanged", Qt::QueuedConnection);
}

void onSceneTopologySignal(void *, calldata_t *)
{
	if (frontendExited || !dock)
		return;
	QMetaObject::invokeMethod(
		dock,
		[]() {
			if (!frontendExited)
				reattachSceneSignals();
		},
		Qt::QueuedConnection);
	QMetaObject::invokeMethod(dock, "onSceneLayoutChanged", Qt::QueuedConnection);
}

void detachSceneSignals()
{
	for (obs_weak_source_t *weak : watchedScenes) {
		if (!weak)
			continue;
		OBSSourceAutoRelease prev = obs_weak_source_get_source(weak);
		if (prev) {
			if (signal_handler_t *sh = obs_source_get_signal_handler(prev)) {
				signal_handler_disconnect(sh, "item_add", onSceneTopologySignal, nullptr);
				signal_handler_disconnect(sh, "item_remove", onSceneTopologySignal, nullptr);
				signal_handler_disconnect(sh, "reorder", onSceneItemSignal, nullptr);
				signal_handler_disconnect(sh, "item_visible", onSceneItemSignal, nullptr);
				signal_handler_disconnect(sh, "item_transform", onSceneItemSignal, nullptr);
			}
		}
		obs_weak_source_release(weak);
	}
	watchedScenes.clear();

	for (obs_weak_source_t *weak : watchedVideoSources) {
		if (!weak)
			continue;
		OBSSourceAutoRelease prev = obs_weak_source_get_source(weak);
		if (prev) {
			if (signal_handler_t *sh = obs_source_get_signal_handler(prev)) {
				signal_handler_disconnect(sh, "filter_add", onSceneTopologySignal, nullptr);
				signal_handler_disconnect(sh, "filter_remove", onSceneTopologySignal, nullptr);
			}
		}
		obs_weak_source_release(weak);
	}
	watchedVideoSources.clear();

	for (obs_weak_source_t *weak : watchedFilters) {
		if (!weak)
			continue;
		OBSSourceAutoRelease prev = obs_weak_source_get_source(weak);
		if (prev) {
			if (signal_handler_t *sh = obs_source_get_signal_handler(prev))
				signal_handler_disconnect(sh, "enable", onSceneItemSignal, nullptr);
		}
		obs_weak_source_release(weak);
	}
	watchedFilters.clear();
}

void watchVideoSourceFilters(obs_source_t *src, std::unordered_set<const obs_source_t *> &seen)
{
	if (!src || !seen.insert(src).second)
		return;
	if (signal_handler_t *sh = obs_source_get_signal_handler(src)) {
		signal_handler_connect(sh, "filter_add", onSceneTopologySignal, nullptr);
		signal_handler_connect(sh, "filter_remove", onSceneTopologySignal, nullptr);
		watchedVideoSources.push_back(obs_source_get_weak_source(src));
	}
	obs_source_enum_filters(
		src,
		[](obs_source_t *, obs_source_t *filter, void *param) {
			auto *seenSet = static_cast<std::unordered_set<const obs_source_t *> *>(param);
			if (!filter || !seenSet->insert(filter).second)
				return;
			if (signal_handler_t *fsh = obs_source_get_signal_handler(filter)) {
				signal_handler_connect(fsh, "enable", onSceneItemSignal, nullptr);
				watchedFilters.push_back(obs_source_get_weak_source(filter));
			}
		},
		&seen);
}

void watchSceneRecursive(obs_source_t *sceneSrc, int depth, std::unordered_set<const obs_source_t *> &seen)
{
	if (!sceneSrc || depth > 8 || !seen.insert(sceneSrc).second)
		return;
	if (signal_handler_t *sh = obs_source_get_signal_handler(sceneSrc)) {
		signal_handler_connect(sh, "item_add", onSceneTopologySignal, nullptr);
		signal_handler_connect(sh, "item_remove", onSceneTopologySignal, nullptr);
		signal_handler_connect(sh, "reorder", onSceneItemSignal, nullptr);
		signal_handler_connect(sh, "item_visible", onSceneItemSignal, nullptr);
		signal_handler_connect(sh, "item_transform", onSceneItemSignal, nullptr);
		watchedScenes.push_back(obs_source_get_weak_source(sceneSrc));
	}
	obs_scene_t *scene = obs_group_or_scene_from_source(sceneSrc);
	if (!scene)
		return;

	struct ChildCtx {
		int depth;
		std::unordered_set<const obs_source_t *> *seen;
	};
	ChildCtx ctx{depth + 1, &seen};
	auto visit = [](obs_scene_t *, obs_sceneitem_t *item, void *param) -> bool {
		auto *c = static_cast<ChildCtx *>(param);
		if (!item || !c)
			return true;
		obs_source_t *childSrc = obs_sceneitem_get_source(item);
		if (!childSrc)
			return true;
		if (obs_sceneitem_is_group(item) || obs_source_get_type(childSrc) == OBS_SOURCE_TYPE_SCENE)
			watchSceneRecursive(childSrc, c->depth, *c->seen);
		else if ((obs_source_get_output_flags(childSrc) & OBS_SOURCE_VIDEO) != 0)
			watchVideoSourceFilters(childSrc, *c->seen);
		return true;
	};
	obs_scene_enum_items(scene, visit, &ctx);
}

void reattachSceneSignals()
{
	detachSceneSignals();
	if (frontendExited)
		return;
	OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
	if (!cur)
		return;
	std::unordered_set<const obs_source_t *> seen;
	watchSceneRecursive(cur, 0, seen);
}

void disconnectSourceSignals()
{
	if (!sourceSignalsConnected)
		return;
	if (signal_handler_t *sh = obs_get_signal_handler()) {
		signal_handler_disconnect(sh, "source_create", onSourceSignal, nullptr);
		signal_handler_disconnect(sh, "source_destroy", onSourceSignal, nullptr);
		signal_handler_disconnect(sh, "source_rename", onSourceSignal, nullptr);
	}
	sourceSignalsConnected = false;
}

void onSave(obs_data_t *saveData, bool saving, void *)
{
	if (!saveData || clipHotkeyId == OBS_INVALID_HOTKEY_ID)
		return;
	if (saving) {
		OBSDataArrayAutoRelease arr = obs_hotkey_save(clipHotkeyId);
		obs_data_set_array(saveData, kClipHotkeySaveKey, arr);
	} else {
		OBSDataArrayAutoRelease arr = obs_data_get_array(saveData, kClipHotkeySaveKey);
		obs_hotkey_load(clipHotkeyId, arr);
	}
}

void onFrontendEvent(enum obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_EXIT:
		frontendExited = true;
		if (dock)
			dock->prepareShutdown();
		stormclip::httpShutdown();
		detachSceneSignals();
		disconnectSourceSignals();
		if (saveCallbackRegistered) {
			obs_frontend_remove_save_callback(onSave, nullptr);
			saveCallbackRegistered = false;
		}
		if (clipHotkeyId != OBS_INVALID_HOTKEY_ID) {
			obs_hotkey_unregister(clipHotkeyId);
			clipHotkeyId = OBS_INVALID_HOTKEY_ID;
		}
		if (callbackRegistered) {
			obs_frontend_remove_event_callback(onFrontendEvent, nullptr);
			callbackRegistered = false;
		}
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		if (dock)
			dock->detachCleanVideoTrack();
		detachSceneSignals();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
		reattachSceneSignals();
		if (dock) {
			dock->syncCleanVideoSource();
			QMetaObject::invokeMethod(dock, "refreshCleanAudio", Qt::QueuedConnection);
			QMetaObject::invokeMethod(dock, "refreshSceneLayoutNow", Qt::QueuedConnection);
		}
		break;
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_PROFILE_CHANGED:
	case OBS_FRONTEND_EVENT_STREAMING_STARTING:
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
	case OBS_FRONTEND_EVENT_RECORDING_STARTING:
	case OBS_FRONTEND_EVENT_RECORDING_STARTED:
	case OBS_FRONTEND_EVENT_RECORDING_STOPPING:
	case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STARTING:
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STARTED:
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STOPPING:
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STOPPED:
	case OBS_FRONTEND_EVENT_VIRTUALCAM_STARTED:
	case OBS_FRONTEND_EVENT_VIRTUALCAM_STOPPED:
		// Attach Track 1 synchronously before OBS starts the streaming output, clear startup guard on start, and detach on stop.
		if (event == OBS_FRONTEND_EVENT_STREAMING_STARTING && dock)
			dock->onStreamingStarting();
		if (event == OBS_FRONTEND_EVENT_STREAMING_STARTED && dock)
			dock->onStreamingStarted();
		if (event == OBS_FRONTEND_EVENT_STREAMING_STOPPED && dock)
			dock->detachCleanVideoTrack();
		// After OBS has finished what it is doing: some of these arrive in the middle of a profile switch.
		if (dock)
			QMetaObject::invokeMethod(dock, "refresh", Qt::QueuedConnection);
		if (event == OBS_FRONTEND_EVENT_STREAMING_STARTED || event == OBS_FRONTEND_EVENT_STREAMING_STOPPED) {
			if (dock) {
				const bool liveNow = event == OBS_FRONTEND_EVENT_STREAMING_STARTED;
				QMetaObject::invokeMethod(dock, "onStreamingStateChanged", Qt::QueuedConnection,
							  Q_ARG(bool, liveNow));
				QMetaObject::invokeMethod(dock, "syncCloud", Qt::QueuedConnection);
			}
		}
		if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING && dock) {
			reattachSceneSignals();
			const bool selfTest = stormclip::isSelfTestArmed();
			showOnce(selfTest);
			QMetaObject::invokeMethod(dock, "loadAccount", Qt::QueuedConnection);
			if (selfTest)
				QMetaObject::invokeMethod(dock, "selfTest", Qt::QueuedConnection);
		}
		break;
	default:
		break;
	}
}

} // namespace

MODULE_EXPORT const char *obs_module_name(void)
{
	return "StormClip";
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Description");
}

bool obs_module_load(void)
{
	frontendExited = false;
	callbackRegistered = false;
	saveCallbackRegistered = false;
	clipHotkeyId = OBS_INVALID_HOTKEY_ID;
	stormclip::httpInit();

	auto *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	if (!window) {
		obs_log(LOG_WARNING, "no main window: the dock was not added");
		return true;
	}
	dock = new stormclip::Dock(window);
	if (!obs_frontend_add_dock_by_id(kDockId, "StormClip", dock)) {
		obs_log(LOG_WARNING, "the dock was not added");
		delete dock;
		return true;
	}
	clipHotkeyId = obs_hotkey_register_frontend(kClipHotkeyName, obs_module_text("Hotkey.ClipLastMinute"),
						    onClipHotkey, nullptr);
	obs_frontend_add_save_callback(onSave, nullptr);
	saveCallbackRegistered = true;
	if (signal_handler_t *sh = obs_get_signal_handler()) {
		signal_handler_connect(sh, "source_create", onSourceSignal, nullptr);
		signal_handler_connect(sh, "source_destroy", onSourceSignal, nullptr);
		signal_handler_connect(sh, "source_rename", onSourceSignal, nullptr);
		sourceSignalsConnected = true;
	}
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	callbackRegistered = true;
	obs_log(LOG_INFO, "loaded (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	// On a normal OBS shutdown, OBS_FRONTEND_EVENT_EXIT already ran before OBS tore down the frontend API.
	if (!frontendExited) {
		if (dock)
			dock->prepareShutdown();
		stormclip::httpShutdown();
		detachSceneSignals();
		disconnectSourceSignals();
		if (saveCallbackRegistered) {
			obs_frontend_remove_save_callback(onSave, nullptr);
			saveCallbackRegistered = false;
		}
		if (clipHotkeyId != OBS_INVALID_HOTKEY_ID) {
			obs_hotkey_unregister(clipHotkeyId);
			clipHotkeyId = OBS_INVALID_HOTKEY_ID;
		}
		if (callbackRegistered) {
			obs_frontend_remove_event_callback(onFrontendEvent, nullptr);
			callbackRegistered = false;
		}
		if (dock)
			obs_frontend_remove_dock(kDockId);
	}
	obs_log(LOG_INFO, "unloaded");
}
