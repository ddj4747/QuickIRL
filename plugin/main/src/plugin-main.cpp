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

#include <API_Endpoint.h>
#include <EventManager.h>
#include <Logger.h>
#include <PluginFrontend.h>
#include <PluginInfoSource.h>
#include <PluginSource.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

class PluginLifecycle final {
public:
	PluginLifecycle() = delete;

	static bool load() {
		Logger::setCallback(&PluginLifecycle::forwardLog);

		if (!API_Endpoint::getInstance().start()) {
			obs_log(LOG_ERROR, "API endpoint failed to start; continuing without local web panel");
		}

		PluginSource::registerType();
		PluginInfoSource::registerType();

		obs_frontend_add_event_callback(&PluginLifecycle::onFrontendEvent, nullptr);
		s_frontendCallbackRegistered.store(true);
		obs_log(LOG_INFO, "plugin loaded successfully (version %s)", PLUGIN_VERSION);
		return true;
	}

	static void unload() {
		prepareShutdown();
		unregisterFrontendCallback();

		if (PluginFrontend::isRunning()) {
			PluginFrontend::stop();
		}

		API_Endpoint::getInstance().stop();

		EventManager::destroy();
		obs_log(LOG_INFO, "plugin unloaded (version %s)", PLUGIN_VERSION);
		Logger::resetCallback();
	}

private:
	static void forwardLog(const Logger::Level level, const std::string_view message) {
		int obsLevel = LOG_INFO;
		switch (level) {
		case Logger::Level::Debug:
			obsLevel = LOG_DEBUG;
			break;
		case Logger::Level::Info:
			obsLevel = LOG_INFO;
			break;
		case Logger::Level::Warning:
			obsLevel = LOG_WARNING;
			break;
		case Logger::Level::Error:
			obsLevel = LOG_ERROR;
			break;
		}
		obs_log(obsLevel, "%.*s", static_cast<int>(message.size()), message.data());
	}

	static void unregisterFrontendCallback() {
		if (s_frontendCallbackRegistered.exchange(false)) {
			obs_frontend_remove_event_callback(&PluginLifecycle::onFrontendEvent, nullptr);
		}
	}

	static void prepareShutdown() {
		if (s_shutdownPrepared.exchange(true)) {
			return;
		}

		PluginSource::prepareForShutdown();

		if (PluginFrontend::isRunning()) {
			PluginFrontend::get()->prepareForShutdown();
		}
	}

	static void onFrontendEvent(const obs_frontend_event event, void *) {
		if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
			if (!PluginFrontend::isRunning()) {
				PluginFrontend::start();
			}
		} else if (event == OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN) {
			prepareShutdown();
		} else if (event == OBS_FRONTEND_EVENT_EXIT) {
			prepareShutdown();
			unregisterFrontendCallback();
			PluginFrontend::stop();
		}
	}

	static std::atomic<bool> s_shutdownPrepared;
	static std::atomic<bool> s_frontendCallbackRegistered;
};

std::atomic<bool> PluginLifecycle::s_shutdownPrepared{false};
std::atomic<bool> PluginLifecycle::s_frontendCallbackRegistered{false};

bool obs_module_load(void) {
	return PluginLifecycle::load();
}

void obs_module_unload(void) {
	PluginLifecycle::unload();
}
