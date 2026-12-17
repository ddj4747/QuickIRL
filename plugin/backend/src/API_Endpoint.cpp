#include <API_Endpoint.h>
#include <obs-helpers.h>
#include <CertificateManager.h>
#include <obs-module.h>
#include <plugin-support.h>
#include <nlohmann/json.hpp>
#include <PluginSource.h>

#include <QCoreApplication>
#include <QThread>
#include <QUuid>

#include <openssl/crypto.h>
#include <openssl/sha.h>

#include <cstring>
#include <functional>
#include <memory>
#include <util/platform.h>
#include <util/bmem.h>

bool API_Endpoint::constantTimeEquals(const std::string &a, const std::string &b) {
	unsigned char hashA[SHA256_DIGEST_LENGTH] = {};
	unsigned char hashB[SHA256_DIGEST_LENGTH] = {};
	SHA256(reinterpret_cast<const unsigned char *>(a.data()), a.size(), hashA);
	SHA256(reinterpret_cast<const unsigned char *>(b.data()), b.size(), hashB);
	return CRYPTO_memcmp(hashA, hashB, SHA256_DIGEST_LENGTH) == 0 && a.size() == b.size();
}

bool API_Endpoint::runOnUiThread(const std::function<void()> &function) {
	if (getInstance().m_stopping.load()) {
		return false;
	}

	QCoreApplication *app = QCoreApplication::instance();
	if (!app || QThread::currentThread() == app->thread()) {
		function();
		return true;
	}

	bool executed = false;
	QMetaObject::invokeMethod(
		app,
		[&function, &executed] {
			if (!getInstance().m_stopping.load()) {
				function();
				executed = true;
			}
		},
		Qt::BlockingQueuedConnection);
	return executed;
}

bool API_Endpoint::postToUiThread(std::function<void()> function) {
	if (getInstance().m_stopping.load()) {
		return false;
	}

	QCoreApplication *app = QCoreApplication::instance();
	if (!app || QThread::currentThread() == app->thread()) {
		function();
		return true;
	}

	return QMetaObject::invokeMethod(
		app,
		[fn = std::move(function)]() {
			if (!getInstance().m_stopping.load()) {
				fn();
			}
		},
		Qt::QueuedConnection);
}

API_Endpoint &API_Endpoint::getInstance() {
	static API_Endpoint instance = API_Endpoint();
	return instance;
}

bool API_Endpoint::start() {
	if (m_httpThread.joinable()) {
		return true;
	}

	m_stopping.store(false);

	char *configDir = obs_module_config_path("");
	if (!configDir) {
		obs_log(LOG_ERROR, "Plugin config folder wasn't found.");
		return false;
	}

	os_mkdirs(configDir);
	const std::filesystem::path configPath(configDir);
	bfree(configDir);

	const std::filesystem::path keyPath(configPath / "key.pem");
	const std::filesystem::path certPath(configPath / "cert.pem");

	if (!CertificateManager::ensureValidCertificate(keyPath, certPath)) {
		obs_log(LOG_ERROR, "Failed to initialize TLS certificate in config folder.");
		return false;
	}

	char *settingsPath = obs_module_config_path(QString("%1_config.json").arg(PLUGIN_NAME).toUtf8().constData());
	if (!settingsPath) {
		return false;
	}

	obs_data_t *settings = obs_data_create_from_json_file(settingsPath);
	if (!settings) {
		settings = obs_data_create();
	}

	obs_data_set_default_bool(settings, "webPanelEnabled", true);
	QString accessKey = QString::fromUtf8(obs_data_get_string(settings, "webPanelAccessKey"));

	if (accessKey.isEmpty()) {
		accessKey = QUuid::createUuid().toString(QUuid::WithoutBraces);
		obs_data_set_string(settings, "webPanelAccessKey", accessKey.toUtf8().constData());

		if (!obs_data_save_json_safe(settings, settingsPath, "tmp", "bak")) {
			obs_data_release(settings);
			bfree(settingsPath);
			return false;
		}
	}

	bool initialEnabled = true;
	{
		std::lock_guard<std::mutex> lock(m_authMutex);
		m_accessKey = obs_helpers::toStdString(accessKey);
		m_enabled = obs_data_get_bool(settings, "webPanelEnabled");
		initialEnabled = m_enabled;
	}

	obs_data_release(settings);
	bfree(settingsPath);

	m_server = std::make_unique<httplib::SSLServer>(certPath.string().c_str(), keyPath.string().c_str());
	if (!m_server->is_valid()) {
		m_server.reset();
		return false;
	}

	m_server->set_tcp_nodelay(true);
	m_server->set_read_timeout(API_TIMEOUT_SECONDS, 0);
	m_server->set_write_timeout(API_TIMEOUT_SECONDS, 0);
	m_server->set_keep_alive_timeout(API_TIMEOUT_SECONDS);
	m_server->set_payload_max_length(API_MAX_PAYLOAD_BYTES);

	m_server->set_pre_routing_handler([this](const httplib::Request &req, httplib::Response &res) {
		if (!authorize(req, res)) {
			return httplib::Server::HandlerResponse::Handled;
		}
		return httplib::Server::HandlerResponse::Unhandled;
	});

	registerEndpoints();
	if (!m_server->bind_to_port(API_SERVER_HOST, API_SERVER_PORT)) {
		obs_log(LOG_ERROR, "API endpoint failed to bind to %s:%d", API_SERVER_HOST, API_SERVER_PORT);
		m_server.reset();
		return false;
	}

	m_portForwarder = std::make_unique<PortForwarder>(getPort(), PortForwarder::Protocol::TCP);
	QObject::connect(m_portForwarder.get(), &PortForwarder::availabilityChanged, m_portForwarder.get(),
			 [this](const bool available) {
				 bool enabled = false;
				 {
					 std::lock_guard<std::mutex> lock(m_authMutex);
					 enabled = m_enabled;
				 }
				 if (enabled && available && m_portForwarder && !m_portForwarder->isForwarded()) {
					 obs_log(LOG_INFO, "UPnP became available; forwarding API endpoint port %u.",
						 getPort());
					 m_portForwarder->forward();
				 }
			 });
	if (initialEnabled && PortForwarder::isForwardingPossible()) {
		m_portForwarder->forward();
	}

	m_httpExited.store(false);
	m_httpThread = std::thread([this] {
		m_server->listen_after_bind();
		m_httpExited.store(true);
	});

	return true;
}

void API_Endpoint::stop() {
	m_stopping.store(true);

	if (m_server) {
		m_server->stop();
	}

	if (m_httpThread.joinable()) {
		QCoreApplication *app = QCoreApplication::instance();

		while (app && QThread::currentThread() == app->thread() && !m_httpExited.load()) {
			QCoreApplication::processEvents();
			QThread::msleep(SHUTDOWN_POLL_INTERVAL_MS);
		}

		m_httpThread.join();
	}

	m_server.reset();
	m_portForwarder.reset();
}

bool API_Endpoint::authorize(const httplib::Request &req, httplib::Response &res) const {
	std::string accessKey;
	bool enabled = false;
	{
		std::lock_guard<std::mutex> lock(m_authMutex);
		accessKey = m_accessKey;
		enabled = m_enabled;
	}

	if (!enabled) {
		res.status = httplib::StatusCode::Forbidden_403;
		return false;
	}

	if (accessKey.empty() || !constantTimeEquals(req.get_header_value("Authorization"), accessKey)) {
		res.status = httplib::StatusCode::Unauthorized_401;
		return false;
	}

	return true;
}

void API_Endpoint::setAccessKey(const std::string &accessKey) {
	std::lock_guard<std::mutex> lock(m_authMutex);
	m_accessKey = accessKey;
}

void API_Endpoint::updatePortForwarderState(const bool enabled) {
	if (!m_portForwarder) {
		return;
	}

	if (enabled) {
		if (PortForwarder::isForwardingPossible() && !m_portForwarder->isForwarded()) {
			m_portForwarder->forward();
		}
	} else if (m_portForwarder->isForwarded()) {
		m_portForwarder->close();
	}
}

void API_Endpoint::setEnabled(const bool enabled) {
	{
		std::lock_guard<std::mutex> lock(m_authMutex);
		m_enabled = enabled;
	}

	postToUiThread([this, enabled]() { updatePortForwarderState(enabled); });
}

uint16_t API_Endpoint::getPort() {
	return API_SERVER_PORT;
}

QString API_Endpoint::getIp() const {
	if (!m_portForwarder || !PortForwarder::isForwardingPossible()) {
		return {};
	}

	const std::optional<std::string> address = m_portForwarder->publicAddress();
	if (!address.has_value()) {
		return {};
	}

	return QString::fromUtf8(address->data(), static_cast<qsizetype>(address->size()));
}

void API_Endpoint::registerEndpoints() const {
	m_server->Get("/getBitrates", [](const httplib::Request &, httplib::Response &res) {
		const std::vector<std::pair<std::string, uint64_t>> bitrates = PluginSource::getBitrates();

		nlohmann::json responseJson = nlohmann::json::array();
		for (const auto &[name, bitrate] : bitrates) {
			responseJson.push_back({{"sourceName", name}, {"bitrate", bitrate}});
		}

		res.set_content(responseJson.dump(), "application/json");
		res.status = httplib::StatusCode::OK_200;
	});

	m_server->Get("/getSceneList", [](const httplib::Request &, httplib::Response &res) {
		struct SceneEntry {
			std::string name;
			bool current{false};
		};

		std::vector<SceneEntry> scenes;
		if (!runOnUiThread([&scenes] {
			    obs_frontend_source_list sceneList = {};
			    obs_frontend_get_scenes(&sceneList);
			    obs_source_t *currentScene = obs_frontend_get_current_scene();

			    scenes.reserve(sceneList.sources.num);
			    for (size_t i = 0; i < sceneList.sources.num; i++) {
				    const obs_source_t *source = sceneList.sources.array[i];
				    if (!source) {
					    continue;
				    }

				    const char *name = obs_source_get_name(source);
				    scenes.push_back({name ? name : "", source == currentScene});
			    }

			    obs_source_release(currentScene);
			    obs_frontend_source_list_free(&sceneList);
		    })) {
			res.status = httplib::StatusCode::ServiceUnavailable_503;
			return;
		}

		nlohmann::json responseJson = nlohmann::json::array();
		for (const auto &[name, current] : scenes) {
			responseJson.push_back({{"currentScene", current}, {"sceneName", name}});
		}

		res.set_content(responseJson.dump(), "application/json");
		res.status = httplib::StatusCode::OK_200;
	});

	m_server->Post("/setActiveScene", [](const httplib::Request &req, httplib::Response &res) {
		if (!req.has_param("sceneName")) {
			res.status = httplib::StatusCode::BadRequest_400;
			return;
		}

		const std::string sceneName = req.get_param_value("sceneName");
		obs_source_t *source = obs_get_source_by_name(sceneName.c_str());
		if (!source || !obs_source_is_scene(source)) {
			obs_source_release(source);
			res.status = httplib::StatusCode::BadRequest_400;
			return;
		}

		const bool switched = runOnUiThread([source] { obs_frontend_set_current_scene(source); });
		obs_source_release(source);
		res.status = switched ? httplib::StatusCode::OK_200 : httplib::StatusCode::ServiceUnavailable_503;
	});

	m_server->Post("/startStream", [](const httplib::Request &, httplib::Response &res) {
		res.status = runOnUiThread([] { obs_frontend_streaming_start(); })
				     ? httplib::StatusCode::OK_200
				     : httplib::StatusCode::ServiceUnavailable_503;
	});

	m_server->Post("/stopStream", [](const httplib::Request &, httplib::Response &res) {
		res.status = runOnUiThread([] { obs_frontend_streaming_stop(); })
				     ? httplib::StatusCode::OK_200
				     : httplib::StatusCode::ServiceUnavailable_503;
	});

	m_server->Get("/streamState", [](const httplib::Request &, httplib::Response &res) {
		bool streaming = false;
		if (!runOnUiThread([&streaming] { streaming = obs_frontend_streaming_active(); })) {
			res.status = httplib::StatusCode::ServiceUnavailable_503;
			return;
		}

		const nlohmann::json responseJson = {{"status", streaming}};
		res.set_content(responseJson.dump(), "application/json");
		res.status = httplib::StatusCode::OK_200;
	});

	m_server->Get("/getPluginSources", [](const httplib::Request &, httplib::Response &res) {
		struct SourceEntry {
			std::string name;
			obs_source_t *source{nullptr};
		};

		std::vector<SourceEntry> sources;

		obs_enum_sources(
			[](void *data, obs_source_t *source) -> bool {
				auto &sourcesData = *static_cast<std::vector<SourceEntry> *>(data);
				if (obs_source_removed(source)) {
					return true;
				}

				const char *id = obs_source_get_id(source);
				if (!id || strcmp(id, PluginSource::id()) != 0) {
					return true;
				}

				obs_source_t *referenced = obs_source_get_ref(source);
				if (!referenced) {
					return true;
				}

				const char *name = obs_source_get_name(referenced);
				sourcesData.push_back({name ? name : "", referenced});
				return true;
			},
			&sources);

		nlohmann::json responseJson = nlohmann::json::array();
		for (const auto &[name, source] : sources) {
			const PluginSource *pluginSource = PluginSource::fromSource(source);
			responseJson.push_back(
				{{"sourceName", name}, {"streamActive", pluginSource && pluginSource->active()}});
			obs_source_release(source);
		}

		res.set_content(responseJson.dump(), "application/json");
		res.status = httplib::StatusCode::OK_200;
	});
}
