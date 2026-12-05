#include <PluginFrontend.h>
#include <PluginDock.h>
#include <obs-module.h>
#include <plugin-support.h>
#include <util/platform.h>

PluginFrontend *PluginFrontend::s_instance{nullptr};

void PluginFrontend::ensureConfigDirectoryExists() {
	char *configDir = obs_module_config_path("");
	if (!configDir) {
		return;
	}

	os_mkdirs(configDir);
	bfree(configDir);
}

void PluginFrontend::start() {
	if (s_instance) {
		return;
	}

	void *mainWindow = obs_frontend_get_main_window();
	if (!mainWindow) {
		obs_log(LOG_WARNING, "failed to start frontend: main window unavailable");
		return;
	}

	new PluginFrontend(static_cast<QMainWindow *>(mainWindow));
	obs_log(LOG_INFO, "frontend initialized");
}

void PluginFrontend::stop() {
	if (!s_instance) {
		return;
	}

	delete s_instance;
	s_instance = nullptr;
}

PluginFrontend *PluginFrontend::get() {
	assert(s_instance);
	return s_instance;
}

bool PluginFrontend::isRunning() {
	return s_instance;
}

PluginFrontend::PluginFrontend(QMainWindow *window) {
	s_instance = this;
	m_pluginDock = new PluginDock(window);
	m_pluginSettingsWindow = new PluginSettingsWindow(window);
	m_pluginWebPanelWindow = new PluginWebPanelWindow(window);

	m_pluginDock->setSceneSwitcherEnabled(m_pluginSettingsWindow->isSceneSwitcherEnabled());
	QObject::connect(m_pluginDock, &PluginDock::sceneSwitcherToggled, m_pluginSettingsWindow,
			 &PluginSettingsWindow::setSceneSwitcherEnabled);
	QObject::connect(m_pluginSettingsWindow, &PluginSettingsWindow::sceneSwitcherEnabledChanged, m_pluginDock,
			 &PluginDock::setSceneSwitcherEnabled);
}

PluginFrontend::~PluginFrontend() {
	if (m_pluginSettingsWindow) {
		m_pluginSettingsWindow->hide();
		m_pluginSettingsWindow = nullptr;
	}

	if (m_pluginWebPanelWindow) {
		m_pluginWebPanelWindow->hide();
		m_pluginWebPanelWindow = nullptr;
	}

	if (m_pluginDock) {
		m_pluginDock->detach();
		m_pluginDock = nullptr;
	}

	if (m_settings) {
		obs_data_release(m_settings);
		m_settings = nullptr;
	}
}

void PluginFrontend::prepareForShutdown() {
	if (m_shutdownPrepared) {
		return;
	}
	m_shutdownPrepared = true;

	if (m_pluginSettingsWindow) {
		m_pluginSettingsWindow->prepareForShutdown();
		m_pluginSettingsWindow->hide();
	}

	if (m_pluginWebPanelWindow) {
		m_pluginWebPanelWindow->hide();
	}

	if (m_pluginDock) {
		m_pluginDock->prepareForShutdown();
	}
}

void PluginFrontend::hideSettingsWindow() const {
	if (!m_pluginSettingsWindow->isVisible()) {
		return;
	}

	m_pluginSettingsWindow->hide();
}

void PluginFrontend::showSettingsWindow() const {
	if (m_pluginSettingsWindow->isVisible()) {
		return;
	}

	m_pluginSettingsWindow->show();
}

void PluginFrontend::hideWebPanelWindow() const {
	if (!m_pluginWebPanelWindow->isVisible()) {
		return;
	}

	m_pluginWebPanelWindow->hide();
}

void PluginFrontend::showWebPanelWindow() const {
	if (m_pluginWebPanelWindow->isVisible()) {
		return;
	}

	m_pluginWebPanelWindow->show();
}

obs_data_t *PluginFrontend::getSettingsObject() {
	if (m_settings) {
		return m_settings;
	}

	ensureConfigDirectoryExists();

	char *settingsPath = obs_module_config_path(QString("%1_config.json").arg(PLUGIN_NAME).toUtf8());
	assert(settingsPath != nullptr);

	m_settings = obs_data_create_from_json_file(settingsPath);
	if (!m_settings) {
		m_settings = obs_data_create();
	}

	bfree(settingsPath);
	return m_settings;
}

obs_data_t *PluginFrontend::acquireSettingsObject() {
	if (s_instance) {
		obs_data_t *const settings = s_instance->getSettingsObject();
		obs_data_addref(settings);

		return settings;
	}

	char *const settingsPath = obs_module_config_path(QString("%1_config.json").arg(PLUGIN_NAME).toUtf8());
	if (!settingsPath) {
		return obs_data_create();
	}

	obs_data_t *settings = obs_data_create_from_json_file(settingsPath);
	bfree(settingsPath);

	return settings ? settings : obs_data_create();
}

void PluginFrontend::saveSettingsObject() const {
	if (!m_settings) {
		return;
	}

	ensureConfigDirectoryExists();

	char *settingsPath = obs_module_config_path(QString("%1_config.json").arg(PLUGIN_NAME).toUtf8());
	assert(settingsPath != nullptr);

	if (!obs_data_save_json_safe(m_settings, settingsPath, "tmp", "bak")) {
		obs_log(LOG_ERROR, "Failed to save settings to %s", settingsPath);
	}

	bfree(settingsPath);
}

void PluginFrontend::updateSourcesList() const {
	m_pluginDock->updateSourcesList();
}

const QList<QString> &PluginFrontend::getAddedSources() const {
	return m_pluginDock->getSourcesList();
}
