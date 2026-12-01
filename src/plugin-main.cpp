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

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>
#include <util/platform.h>

#include <QDockWidget>
#include <QMainWindow>
#include <QPointer>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

namespace {

const char *const kDockId = "stormclip-dock";

QPointer<stormclip::Dock> dock;
bool callbackRegistered = false;
bool frontendExited = false;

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

void onFrontendEvent(enum obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_EXIT:
		frontendExited = true;
		if (dock)
			dock->prepareShutdown();
		if (callbackRegistered) {
			obs_frontend_remove_event_callback(onFrontendEvent, nullptr);
			callbackRegistered = false;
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
		// After OBS has finished what it is doing: some of these arrive in the middle of a profile switch.
		if (dock)
			QMetaObject::invokeMethod(dock, "refresh", Qt::QueuedConnection);
		if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING && dock) {
			const bool selfTest = stormclip::isSelfTestArmed();
			showOnce(selfTest);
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
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	callbackRegistered = true;
	obs_log(LOG_INFO, "loaded (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	// On a normal OBS shutdown, OBS_FRONTEND_EVENT_EXIT already ran before OBS tore down the frontend API.
	if (!frontendExited) {
		if (callbackRegistered) {
			obs_frontend_remove_event_callback(onFrontendEvent, nullptr);
			callbackRegistered = false;
		}
		if (dock) {
			dock->prepareShutdown();
			obs_frontend_remove_dock(kDockId);
		}
	}
	obs_log(LOG_INFO, "unloaded");
}
