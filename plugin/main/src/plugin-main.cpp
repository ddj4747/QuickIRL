/*
Plugin Name
Copyright (C) 2026 ddj4747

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

#include <obs-module.h>
#include <plugin-support.h>
#include <obs-frontend-api.h>
#include <atomic>

#include <EventManager.h>
#include <PluginFrontend.h>
#include <PluginSource.h>
#include <PluginInfoSource.h>
#include <API_Endpoint.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

namespace {
std::atomic<bool> g_shutdownPrepared{false};
std::atomic<bool> g_frontendCallbackRegistered{false};

void on_frontend_event(obs_frontend_event event, void *);

void unregister_frontend_callback() {
	if (g_frontendCallbackRegistered.exchange(false)) {
		obs_frontend_remove_event_callback(on_frontend_event, nullptr);
	}
}

void prepare_shutdown() {
	if (g_shutdownPrepared.exchange(true)) {
		return;
	}

	PluginSource::prepareForShutdown();

	if (PluginFrontend::isRunning()) {
		PluginFrontend::get()->prepareForShutdown();
	}
}

void on_frontend_event(const obs_frontend_event event, void *) {
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		if (!PluginFrontend::isRunning()) {
			PluginFrontend::start();
		}
	} else if (event == OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN) {
		prepare_shutdown();
	} else if (event == OBS_FRONTEND_EVENT_EXIT) {
		prepare_shutdown();
		unregister_frontend_callback();
		PluginFrontend::stop();
	}
}
} // namespace

bool obs_module_load(void) {
	if (!API_Endpoint::getInstance().start()) {
		obs_log(LOG_ERROR, "API endpoint failed to start; continuing without local web panel");
	}

	PluginSource::registerType();
	PluginInfoSource::registerType();

	obs_frontend_add_event_callback(on_frontend_event, nullptr);
	g_frontendCallbackRegistered.store(true);
	obs_log(LOG_INFO, "plugin loaded successfully (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void) {
	prepare_shutdown();
	unregister_frontend_callback();

	if (PluginFrontend::isRunning()) {
		PluginFrontend::stop();
	}

	API_Endpoint::getInstance().stop();

	EventManager::destroy();
	obs_log(LOG_INFO, "plugin unloaded (version %s)", PLUGIN_VERSION);
}
