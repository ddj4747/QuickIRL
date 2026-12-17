#include <API_Endpoint.h>
#include <CertificateManager.h>
#include <StreamKey.h>

#include <spdlog/spdlog.h>
#include <openssl/crypto.h>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringList>
#include <QUrl>
#include <QtNetwork/QNetworkRequest>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <vector>

void API_Endpoint::rejectFeedRequest(httplib::Response &res, const std::string &message) {
	QJsonObject body;
	body.insert(QStringLiteral("error"), QString::fromStdString(message));
	res.set_content(QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString(), "application/json");
	res.status = httplib::StatusCode::BadRequest_400;
}

bool API_Endpoint::isHttpSuccess(const QVariant &status) {
	return status.isValid() && status.toInt() / c_httpStatusClassDivisor == c_httpSuccessClass;
}

bool API_Endpoint::readAccessKey(const QString &path, QString &key, QString &error) {
	QFile file(path);

	if (!file.open(QIODevice::ReadOnly)) {
		error = file.errorString();
		return false;
	}

	if (file.size() > c_maxKeyFileBytes) {
		error = QStringLiteral("API key file is too large");
		return false;
	}

	const QByteArray contents = file.readAll();

	if (file.error() != QFileDevice::NoError) {
		error = file.errorString();
		return false;
	}

	static const QRegularExpression format(QStringLiteral("^[0-9a-f]{64}$"));
	key = QString::fromLatin1(contents).trimmed();

	if (!format.match(key).hasMatch()) {
		error = QStringLiteral("Invalid API key file");
		return false;
	}

	return true;
}

bool API_Endpoint::prepareAccessKey(const QString &configDirectory, const bool regenerate, QString &key, QString &error,
				    bool &generated, const QString &fileName) {
	generated = false;
	const QString path = QDir(configDirectory).filePath(fileName);

	if (!regenerate && QFile::exists(path)) {
		return readAccessKey(path, key, error);
	}

	if (!QDir().mkpath(configDirectory)) {
		error = QStringLiteral("Could not create relay configuration directory");
		return false;
	}

	std::array<quint32, c_accessKeyWordCount> randomWords;
	QRandomGenerator::system()->fillRange(randomWords.data(), randomWords.size());

	const QByteArray bytes(reinterpret_cast<const char *>(randomWords.data()), sizeof(randomWords));
	const QByteArray encoded = bytes.toHex();
	QSaveFile file(path);

	if (!file.open(QIODevice::WriteOnly) ||
	    !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
	    file.write(encoded) != encoded.size() || !file.commit()) {
		error = file.errorString();
		return false;
	}

	key = QString::fromLatin1(encoded);
	generated = true;

	return true;
}

API_Endpoint &API_Endpoint::getInstance() {
	static API_Endpoint instance;

	return instance;
}

bool API_Endpoint::postToEventLoop(std::function<void()> operation) {
	QCoreApplication *const application = QCoreApplication::instance();

	if (!application || !operation) {
		return false;
	}

	return QMetaObject::invokeMethod(application, std::move(operation), Qt::QueuedConnection);
}

API_Endpoint::~API_Endpoint() {
	stop();
}

bool API_Endpoint::start(const std::filesystem::path &configDirectory, const RelayConfig &config) {
	if (m_server) {
		return false;
	}

	m_config = config;
	{
		const std::lock_guard<std::mutex> lock(m_feedsMutex);
		m_stopping = false;
		m_activeWaiters = 0;
	}

	const QString configuredHost = qEnvironmentVariable("RELAY_PUBLIC_HOST").trimmed();
	m_publicHost.clear();

	if (!configuredHost.isEmpty()) {
		QHostAddress ipAddress;

		if (ipAddress.setAddress(configuredHost)) {
			if (!ipAddress.scopeId().isEmpty()) {
				spdlog::error("RELAY_PUBLIC_HOST must not include an IPv6 scope");
				return false;
			}

			m_publicHost = ipAddress.toString().toStdString();
		} else {
			const QUrl publicUrl(QStringLiteral("https://") + configuredHost);

			if (!publicUrl.isValid() || publicUrl.host().isEmpty() || !publicUrl.userInfo().isEmpty() ||
			    publicUrl.port() != -1 || !publicUrl.path().isEmpty() || publicUrl.hasQuery() ||
			    publicUrl.hasFragment()) {
				spdlog::error("RELAY_PUBLIC_HOST must be an IP address or hostname without a port");
				return false;
			}

			m_publicHost = publicUrl.host().toStdString();
		}
	}

#ifdef _WIN32
	m_keyPath = QDir(QString::fromStdWString(configDirectory.wstring())).filePath(QStringLiteral("api-key"));
#else
	m_keyPath = QDir(QString::fromStdString(configDirectory.string())).filePath(QStringLiteral("api-key"));
#endif

	m_obsKeyPath = QFileInfo(m_keyPath).dir().filePath(QStringLiteral("obs-key"));

	const std::filesystem::path keyPath = configDirectory / "key.pem";
	const std::filesystem::path certPath = configDirectory / "cert.pem";

	if (!CertificateManager::ensureValidCertificate(keyPath, certPath)) {
		spdlog::error("Failed to generate relay API certificate");
		return false;
	}

	m_server = std::make_unique<httplib::SSLServer>(certPath.string().c_str(), keyPath.string().c_str());

	if (!m_server->is_valid()) {
		spdlog::error("Failed to initialize relay API server");
		m_server.reset();
		return false;
	}

	m_server->new_task_queue = [] {
		return new httplib::ThreadPool(c_httpBaseThreads, c_httpMaxThreads);
	};
	m_server->set_socket_options([](const socket_t sock) {
		const int yes = 1;
#ifdef _WIN32
		setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof(yes));
#else
		setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif
	});
	m_server->set_tcp_nodelay(true);
	m_server->set_read_timeout(c_httpTimeoutSec, 0);
	m_server->set_write_timeout(c_httpTimeoutSec, 0);
	m_server->set_payload_max_length(c_maxPayloadBytes);
	m_server->set_pre_routing_handler([this](const httplib::Request &req, httplib::Response &res) {
		if (!authorize(req, res)) {
			return httplib::Server::HandlerResponse::Handled;
		}
		return httplib::Server::HandlerResponse::Unhandled;
	});

	registerEndpoints();

	if (!m_server->bind_to_port("0.0.0.0", m_config.apiPort)) {
		spdlog::error("Failed to initialize or bind relay API server on port {}", m_config.apiPort);
		m_server.reset();
		return false;
	}

	m_obsControl = std::make_unique<ObsControlRelay>();

	if (!m_obsControl->start(certPath, keyPath, m_config.obsControlPort,
				 [this](const httplib::Request &request, httplib::Response &response, const bool obs) {
					 return authorizeKey(request, response, obs ? m_obsKeyPath : m_keyPath);
				 })) {
		m_obsControl.reset();
		m_server->stop();
		m_server.reset();
		return false;
	}

	const QDir executableDirectory(QCoreApplication::applicationDirPath());
#ifdef _WIN32
	const QString executableSuffix = QStringLiteral(".exe");
#else
	const QString executableSuffix;
#endif
	const QString mediaPath = executableDirectory.filePath(QStringLiteral("mediamtx") + executableSuffix);
	m_goIrlPath = executableDirectory.filePath(QStringLiteral("go-irl") + executableSuffix);
	const QString mediaConfig = QDir(QFileInfo(m_keyPath).absolutePath()).filePath(QStringLiteral("mediamtx.yml"));
	m_mediaManager = std::make_unique<MediamtxManager>(mediaPath, mediaConfig, m_config);

	m_publicIpUrl = qEnvironmentVariableIsSet("RELAY_IP_DISCOVERY_URL")
				? qEnvironmentVariable("RELAY_IP_DISCOVERY_URL").trimmed()
				: QStringLiteral("https://api.ipify.org");

	if (m_publicHost.empty() && !m_publicIpUrl.isEmpty()) {
		m_publicIpNetwork = std::make_unique<QNetworkAccessManager>();
		m_publicIpTimer = std::make_unique<QTimer>();
		m_publicIpTimer->setInterval(c_publicIpRefreshIntervalMs);
		QObject::connect(m_publicIpTimer.get(), &QTimer::timeout, m_publicIpNetwork.get(),
				 [this] { refreshPublicIp(); });
		m_publicIpTimer->start();
		refreshPublicIp();
	}

	m_httpThread = std::thread([this] { m_server->listen_after_bind(); });

	return true;
}

void API_Endpoint::refreshPublicIp() {
	if (!m_publicIpNetwork || m_publicIpReply || m_publicIpUrl.isEmpty()) {
		return;
	}

	QNetworkRequest request{QUrl(m_publicIpUrl)};
	request.setTransferTimeout(c_publicIpTimeoutMs);
	QNetworkReply *const reply = m_publicIpNetwork->get(request);
	m_publicIpReply = reply;

	QObject::connect(reply, &QNetworkReply::finished, m_publicIpNetwork.get(), [this, reply]() {
		if (m_publicIpReply == reply) {
			m_publicIpReply.clear();
		}

		const QVariant status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
		const QByteArray contents = reply->readAll().trimmed();
		const bool ok = reply->error() == QNetworkReply::NoError && isHttpSuccess(status);
		reply->deleteLater();

		QHostAddress address;
		if (ok && address.setAddress(QString::fromLatin1(contents)) &&
		    address.protocol() == QAbstractSocket::IPv4Protocol) {
			const std::string publicHost = address.toString().toStdString();
			const std::lock_guard<std::mutex> lock(m_feedsMutex);
			m_publicHost = publicHost;

			for (auto &[streamKey, feed] : m_feeds) {
				feed.link = m_mediaManager
						    ->publishLink(streamKey, feedProtocol(feed.protocol), publicHost)
						    .toStdString();
			}
		} else {
			spdlog::warn("Could not discover public IPv4 address; using the last available host");
		}
	});
}

bool API_Endpoint::parseFeed(const httplib::Request &req, std::string &protocol, std::string &streamKey,
			     std::string &error) {
	QJsonParseError parseError;
	const QByteArray raw = QByteArray::fromRawData(req.body.data(), static_cast<qsizetype>(req.body.size()));
	const QJsonDocument document = QJsonDocument::fromJson(raw, &parseError);

	if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
		error = "Body must be a JSON object";
		return false;
	}

	const QJsonObject object = document.object();
	const QJsonValue protocolValue = object.value(QStringLiteral("protocol"));
	const QJsonValue keyValue = object.value(QStringLiteral("streamKey"));

	if (!protocolValue.isString() || !keyValue.isString()) {
		error = "'protocol' and 'streamKey' must be strings";
		return false;
	}

	const std::string normalizedKey = keyValue.toString().trimmed().toStdString();
	if (!stream_key::isValid(normalizedKey)) {
		error = std::string("streamKey must be ") + stream_key::c_rule;
		return false;
	}

	const QString normalizedProtocol = protocolValue.toString().trimmed().toUpper();
	static const QStringList supportedProtocols{QStringLiteral("MOQ"),    QStringLiteral("SRT"),
						    QStringLiteral("WEBRTC"), QStringLiteral("RTSP"),
						    QStringLiteral("RTMP"),   QStringLiteral("SRTLA")};

	if (!supportedProtocols.contains(normalizedProtocol)) {
		error = "Unsupported protocol";
		return false;
	}

	protocol = normalizedProtocol.toStdString();
	streamKey = normalizedKey;

	return true;
}

StreamProtocol API_Endpoint::feedProtocol(const std::string &protocol) {
	if (protocol == "SRTLA") {
		return StreamProtocol::SRTLA;
	} else if (protocol == "RTSP") {
		return StreamProtocol::RTSP;
	} else if (protocol == "RTMP") {
		return StreamProtocol::RTMP;
	} else if (protocol == "WEBRTC") {
		return StreamProtocol::WebRTC;
	} else if (protocol == "MOQ") {
		return StreamProtocol::MoQ;
	}

	return StreamProtocol::SRT;
}

void API_Endpoint::startFeed(const std::string &protocol, const std::string &streamKey, const std::string &host) {
	const StreamProtocol selectedProtocol = feedProtocol(protocol);
	GoIRL_Process *const goIrl = selectedProtocol == StreamProtocol::SRTLA
					     ? new GoIRL_Process(m_config.srtlaPort, m_config.srtlaSrtPort, m_goIrlPath)
					     : nullptr;
	FeedContext *const context = new FeedContext(streamKey, selectedProtocol, host, m_mediaManager.get(), goIrl);

	if (goIrl) {
		goIrl->setParent(context);
	}

	m_contexts.emplace(streamKey, context);

	QObject::connect(context, &FeedContext::started, context, [this, streamKey](const QString &) {
		bool changed = false;
		{
			const std::lock_guard<std::mutex> lock(m_feedsMutex);
			const std::map<std::string, FeedInfo>::iterator feed = m_feeds.find(streamKey);

			if (feed != m_feeds.end() && feed->second.status == "starting") {
				feed->second.status = "running";
				changed = true;
			}
		}

		if (changed) {
			m_feedsCondition.notify_all();
		}
	});
	QObject::connect(context, &FeedContext::error, context, [this, streamKey](const QString &message) {
		{
			const std::lock_guard<std::mutex> lock(m_feedsMutex);
			const std::map<std::string, FeedInfo>::iterator feed = m_feeds.find(streamKey);

			if (feed != m_feeds.end() && feed->second.status != "stopping") {
				feed->second.status = "failed";
				feed->second.available = false;
				feed->second.error = message.toStdString();
			}
		}

		m_feedsCondition.notify_all();
	});
	const auto setAvailable = [this, streamKey](const bool available) {
		bool changed = false;
		{
			const std::lock_guard<std::mutex> lock(m_feedsMutex);
			const std::map<std::string, FeedInfo>::iterator feed = m_feeds.find(streamKey);

			if (feed != m_feeds.end() && feed->second.status == "running" &&
			    feed->second.available != available) {
				feed->second.available = available;
				changed = true;
			}
		}

		if (changed) {
			m_feedsCondition.notify_all();
		}
	};
	QObject::connect(context, &FeedContext::available, context, [setAvailable] { setAvailable(true); });
	QObject::connect(context, &FeedContext::unavailable, context, [setAvailable] { setAvailable(false); });
	QObject::connect(context, &FeedContext::stopped, context, [this, streamKey, context] {
		{
			const std::lock_guard<std::mutex> lock(m_feedsMutex);
			m_feeds.erase(streamKey);
		}

		m_feedsCondition.notify_all();
		m_contexts.erase(streamKey);
		context->deleteLater();
	});

	context->start();
}

void API_Endpoint::stopFeed(const std::string &streamKey) {
	const std::map<std::string, FeedContext *>::iterator context = m_contexts.find(streamKey);

	if (context != m_contexts.end()) {
		context->second->stop();
	}
}

void API_Endpoint::registerEndpoints() {
	m_server->Post("/feeds", [this](const httplib::Request &req, httplib::Response &res) {
		std::string protocol;
		std::string streamKey;
		std::string error;

		if (!parseFeed(req, protocol, streamKey, error)) {
			rejectFeedRequest(res, error);
			return;
		}

		const QUrl requestHost(QStringLiteral("https://") +
				       QString::fromStdString(req.get_header_value("Host")));
		std::string link;

		{
			const std::lock_guard<std::mutex> lock(m_feedsMutex);
			if (m_stopping) {
				res.status = httplib::StatusCode::ServiceUnavailable_503;
				return;
			}

			std::string host = m_publicHost;

			if (host.empty()) {
				if (!requestHost.isValid() || requestHost.host().isEmpty() ||
				    !requestHost.userInfo().isEmpty() || !requestHost.path().isEmpty() ||
				    requestHost.hasQuery() || requestHost.hasFragment()) {
					res.status = httplib::StatusCode::BadRequest_400;
					return;
				}

				host = requestHost.host().toStdString();
			}

			if (m_feeds.contains(streamKey)) {
				res.status = httplib::StatusCode::Conflict_409;
				return;
			}

			if (protocol == "SRTLA") {
				for (const auto &[key, feed] : m_feeds) {
					if (feed.protocol == "SRTLA" &&
					    (key == streamKey + "-client" || key == streamKey + "-stats" ||
					     streamKey == key + "-client" || streamKey == key + "-stats")) {
						res.status = httplib::StatusCode::Conflict_409;
						return;
					}
				}
			}

			link = m_mediaManager->publishLink(streamKey, feedProtocol(protocol), host).toStdString();

			m_feeds.emplace(
				streamKey,
				FeedInfo{.protocol = protocol, .status = "starting", .error = {}, .link = link});

			if (!postToEventLoop(
				    [this, protocol, streamKey, host] { startFeed(protocol, streamKey, host); })) {
				m_feeds.erase(streamKey);
				res.status = httplib::StatusCode::ServiceUnavailable_503;
				return;
			}
		}

		QJsonObject response;
		response.insert(QStringLiteral("link"), QString::fromStdString(link));

		if (const StreamProtocol selected = feedProtocol(protocol); selected == StreamProtocol::SRTLA) {
			response.insert(QStringLiteral("readPort"), m_config.srtlaSrtPort);
			response.insert(QStringLiteral("readStreamId"), QString::fromStdString(streamKey + "-client"));
		} else {
			response.insert(QStringLiteral("readPort"), m_config.srtPort);
			response.insert(QStringLiteral("readStreamId"),
					MediamtxManager::readStreamId(streamKey, selected));
		}

		res.set_content(QJsonDocument(response).toJson(QJsonDocument::Compact).toStdString(),
				"application/json");
		res.status = httplib::StatusCode::Accepted_202;
	});

	m_server->Get("/obs-control", [this](const httplib::Request &req, httplib::Response &res) {
		std::string host;

		{
			const std::lock_guard<std::mutex> lock(m_feedsMutex);
			host = m_publicHost;
		}

		if (host.empty()) {
			const QUrl requestHost(QStringLiteral("https://") +
					       QString::fromStdString(req.get_header_value("Host")));

			if (!requestHost.isValid() || requestHost.host().isEmpty() ||
			    !requestHost.userInfo().isEmpty() || !requestHost.path().isEmpty() ||
			    requestHost.hasQuery() || requestHost.hasFragment()) {
				res.status = httplib::StatusCode::BadRequest_400;
				return;
			}

			host = requestHost.host().toStdString();
		}

		QUrl address;
		address.setScheme(QStringLiteral("https"));
		address.setHost(QString::fromStdString(host));
		address.setPort(m_config.obsControlPort);

		QUrl websocket(address);
		websocket.setScheme(QStringLiteral("wss"));
		websocket.setPath(QStringLiteral("/_relay/obs"));

		QJsonObject response;
		response.insert(QStringLiteral("address"), address.toString(QUrl::FullyEncoded));
		response.insert(QStringLiteral("websocket"), websocket.toString(QUrl::FullyEncoded));
		res.set_content(QJsonDocument(response).toJson(QJsonDocument::Compact).toStdString(),
				"application/json");
		res.status = httplib::StatusCode::OK_200;
	});

	m_server->Get("/status", [](const httplib::Request &, httplib::Response &res) {
		res.set_content(R"({"status":"ok"})", "application/json");
		res.status = httplib::StatusCode::OK_200;
	});

	m_server->Delete("/feeds", [this](const httplib::Request &req, httplib::Response &res) {
		std::string protocol;
		std::string streamKey;
		std::string error;

		if (!parseFeed(req, protocol, streamKey, error)) {
			rejectFeedRequest(res, error);
			return;
		}

		const std::lock_guard<std::mutex> lock(m_feedsMutex);

		const std::map<std::string, FeedInfo>::iterator feed = m_feeds.find(streamKey);

		if (feed == m_feeds.end() || feed->second.protocol != protocol) {
			res.status = httplib::StatusCode::NotFound_404;
			return;
		}

		if (feed->second.status == "stopping") {
			res.status = httplib::StatusCode::Accepted_202;
			return;
		}

		const std::string previousStatus = feed->second.status;
		feed->second.status = "stopping";

		if (!postToEventLoop([this, streamKey] { stopFeed(streamKey); })) {
			feed->second.status = previousStatus;
			res.status = httplib::StatusCode::ServiceUnavailable_503;
			return;
		}

		feed->second.available = false;
		m_feedsCondition.notify_all();
		res.status = httplib::StatusCode::Accepted_202;
	});

	m_server->Get("/feeds", [this](const httplib::Request &req, httplib::Response &res) {
		int waitMs = 0;
		if (req.has_param("waitMs")) {
			const std::string rawWait = req.get_param_value("waitMs");
			int parsedWait = 0;
			const auto [ptr, ec] =
				std::from_chars(rawWait.data(), rawWait.data() + rawWait.size(), parsedWait);
			if (ec == std::errc{} && ptr == rawWait.data() + rawWait.size()) {
				waitMs = std::clamp(parsedWait, 0, c_maxLongPollWaitMs);
			}
		}

		const bool hasWatchKey = waitMs > 0 && req.has_param("streamKey");
		const std::string watchStreamKey = hasWatchKey ? req.get_param_value("streamKey") : std::string{};
		const std::string knownParam = req.has_param("knownAvailable") ? req.get_param_value("knownAvailable")
									       : "";
		const bool knownAvailable = knownParam == "1" || knownParam == "true";

		std::vector<std::pair<std::string, FeedInfo>> snapshot;
		{
			std::unique_lock<std::mutex> lock(m_feedsMutex);

			if (hasWatchKey && m_activeWaiters < c_maxLongPollWaiters) {
				++m_activeWaiters;
				const auto deadline =
					std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
				const auto predicate = [&]() {
					if (m_stopping) {
						return true;
					}

					const std::map<std::string, FeedInfo>::const_iterator feed =
						m_feeds.find(watchStreamKey);
					if (feed == m_feeds.end()) {
						return true;
					}

					return feed->second.available != knownAvailable ||
					       feed->second.status == "failed";
				};

				while (!predicate()) {
					const auto now = std::chrono::steady_clock::now();
					if (now >= deadline) {
						break;
					}

					const auto sliceEnd =
						std::min(deadline, now + std::chrono::milliseconds(c_longPollSliceMs));
					if (m_feedsCondition.wait_until(lock, sliceEnd, predicate)) {
						break;
					}

					if (req.is_connection_closed && req.is_connection_closed()) {
						break;
					}
				}
				--m_activeWaiters;
			}

			snapshot.reserve(m_feeds.size());
			for (const std::pair<const std::string, FeedInfo> &entry : m_feeds) {
				snapshot.emplace_back(entry.first, entry.second);
			}
		}

		QJsonArray feeds;
		for (const auto &[streamKey, feed] : snapshot) {
			QJsonObject entryObject;
			entryObject.insert(QStringLiteral("protocol"), QString::fromStdString(feed.protocol));
			entryObject.insert(QStringLiteral("streamKey"), QString::fromStdString(streamKey));
			entryObject.insert(QStringLiteral("status"), QString::fromStdString(feed.status));
			entryObject.insert(QStringLiteral("link"), QString::fromStdString(feed.link));
			entryObject.insert(QStringLiteral("available"), feed.available);

			if (!feed.error.empty()) {
				entryObject.insert(QStringLiteral("error"), QString::fromStdString(feed.error));
			}

			feeds.append(entryObject);
		}

		res.set_content(QJsonDocument(feeds).toJson(QJsonDocument::Compact).toStdString(), "application/json");
		res.status = httplib::StatusCode::OK_200;
	});
}

bool API_Endpoint::authorize(const httplib::Request &req, httplib::Response &res) const {
	return authorizeKey(req, res, m_keyPath);
}

bool API_Endpoint::authorizeKey(const httplib::Request &req, httplib::Response &res, const QString &path) {
	QString key;
	QString error;

	if (!readAccessKey(path, key, error)) {
		spdlog::error("Failed to read relay API key: {}", error.toStdString());
		res.status = httplib::StatusCode::ServiceUnavailable_503;
		return false;
	}

	const QByteArray expected = key.toLatin1();
	const std::string supplied = req.get_header_value("Authorization");

	if (supplied.size() != static_cast<size_t>(expected.size()) ||
	    CRYPTO_memcmp(supplied.data(), expected.constData(), supplied.size()) != 0) {
		res.status = httplib::StatusCode::Unauthorized_401;
		return false;
	}

	return true;
}

void API_Endpoint::stop() {
	{
		const std::lock_guard<std::mutex> lock(m_feedsMutex);
		m_stopping = true;
	}
	m_feedsCondition.notify_all();

	if (m_obsControl) {
		m_obsControl->stop();
		m_obsControl.reset();
	}

	if (m_server) {
		m_server->stop();
	}

	if (m_httpThread.joinable()) {
		m_httpThread.join();
	}

	m_server.reset();

	for (const std::pair<const std::string, FeedContext *> &entry : m_contexts) {
		delete entry.second;
	}

	m_contexts.clear();
	m_publicIpTimer.reset();
	m_publicIpNetwork.reset();
	m_publicIpReply.clear();
	m_mediaManager.reset();

	const std::lock_guard<std::mutex> lock(m_feedsMutex);
	m_feeds.clear();
}
