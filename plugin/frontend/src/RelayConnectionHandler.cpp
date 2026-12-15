#define CPPHTTPLIB_OPENSSL_SUPPORT

#include <RelayConnectionHandler.h>
#include <PluginFrontend.h>
#include <StreamKey.h>
#include <plugin-support.h>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <QUrlQuery>
#include <httplib/httplib.h>
#include <magic_enum/magic_enum.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace {
enum class RelayMethod { Get, Post, Delete };

struct RelayResponse {
	int status{0};
	std::string body;
	std::string error;
};

constexpr int c_longPollWaitMs = 25000;
constexpr std::chrono::milliseconds c_fallbackPollInterval(250);
constexpr std::chrono::milliseconds c_errorBackoffMin(250);
constexpr std::chrono::milliseconds c_errorBackoffMax(10000);
constexpr std::chrono::milliseconds c_fastResponseThreshold(200);

std::string relayOrigin(const QUrl &url) {
	return url.adjusted(QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment | QUrl::RemoveUserInfo)
		.toString()
		.toStdString();
}

void configureRelayClient(httplib::Client &client, const std::chrono::seconds readTimeout) {
	client.enable_server_certificate_verification(false);
	client.enable_server_hostname_verification(false);
	client.set_tcp_nodelay(true);
	client.set_connection_timeout(std::chrono::seconds(10));
	client.set_read_timeout(readTimeout);
	client.set_write_timeout(std::chrono::seconds(10));
}

// OBS ships Qt without TLS backends, so QNetworkAccessManager cannot do HTTPS there.
RelayResponse sendRelayRequest(const QUrl &url, const QByteArray &apiKey, const RelayMethod method,
			       const QByteArray &body) {
	httplib::Client client(relayOrigin(url));
	configureRelayClient(client, std::chrono::seconds(10));

	const httplib::Headers headers{{"Authorization", apiKey.toStdString()}};
	const std::string path = url.path(QUrl::FullyEncoded).toStdString();
	const std::string content = body.toStdString();
	httplib::Result result;

	switch (method) {
	case RelayMethod::Get:
		result = client.Get(path, headers);
		break;
	case RelayMethod::Post:
		result = client.Post(path, headers, content, "application/json");
		break;
	case RelayMethod::Delete:
		result = client.Delete(path, headers, content, "application/json");
		break;
	}

	if (!result) {
		return {0, {}, httplib::to_string(result.error())};
	}

	return {result->status, result->body, {}};
}

void runRelayRequest(const QUrl &url, const QByteArray &apiKey, const RelayMethod method, const QByteArray &body,
		     std::function<void(const RelayResponse &)> done = {}) {
	QThreadPool::globalInstance()->start([url, apiKey, method, body, done]() {
		const RelayResponse response = sendRelayRequest(url, apiKey, method, body);

		if (done) {
			QMetaObject::invokeMethod(
				QCoreApplication::instance(), [done, response]() { done(response); },
				Qt::QueuedConnection);
		}
	});
}
} // namespace

struct RelayConnectionHandler::AvailabilityWatcher {
	httplib::Client client;
	std::mutex sleepMutex;
	std::condition_variable sleepCondition;
	std::atomic<bool> stopping{false};
	std::jthread thread;

	explicit AvailabilityWatcher(const QUrl &feedUrl) : client(relayOrigin(feedUrl)) {
		configureRelayClient(client, std::chrono::seconds(30));
		client.set_keep_alive(true);
	}

	~AvailabilityWatcher() { stop(); }

	void stop() {
		if (stopping.exchange(true)) {
			return;
		}

		client.stop();
		sleepCondition.notify_all();
		if (thread.joinable()) {
			thread.join();
		}
	}

	void waitBeforeNextRequest(const std::chrono::milliseconds delay) {
		std::unique_lock<std::mutex> lock(sleepMutex);
		sleepCondition.wait_for(lock, delay, [this]() { return stopping.load(); });
	}
};

RelayConnectionHandler::RelayConnectionHandler(QObject *parent) : ConnectionHandler(parent) {}

RelayConnectionHandler::~RelayConnectionHandler() {
	stop();
}

void RelayConnectionHandler::start(const std::string &streamId, const StreamProtocol protocol) {
	obs_data_t *const settings = PluginFrontend::acquireSettingsObject();
	QString relayAddress = QString::fromUtf8(obs_data_get_string(settings, "relayServerUrl")).trimmed();
	const QByteArray apiKey = QByteArray(obs_data_get_string(settings, "relayServerApiKey")).trimmed();
	obs_data_release(settings);

	if (relayAddress.isEmpty()) {
		emit streamError(QString::fromStdString(streamId),
				 QStringLiteral("Enter a relay server URL in the plugin connection settings."));

		return;
	}

	if (!relayAddress.contains(QStringLiteral("://"))) {
		relayAddress.prepend(QStringLiteral("https://"));
	}

	const QUrl urlInput(relayAddress);
	const QString scheme = urlInput.scheme();
	if (!urlInput.isValid() ||
	    (scheme.compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0 &&
	     scheme.compare(QStringLiteral("http"), Qt::CaseInsensitive) != 0) ||
	    urlInput.host().isEmpty()) {
		emit streamError(
			QString::fromStdString(streamId),
			QStringLiteral(
				"Enter a valid HTTP or HTTPS relay server URL in the plugin connection settings."));

		return;
	}

	if (apiKey.isEmpty()) {
		emit streamError(QString::fromStdString(streamId),
				 QStringLiteral("Enter the relay server API key in the plugin connection settings."));

		return;
	}

	if (!stream_key::isValid(streamId)) {
		emit streamError(QString::fromStdString(streamId),
				 QStringLiteral("To stream through a relay, the Stream ID must be %1.")
					 .arg(QString::fromLatin1(stream_key::c_rule)));

		return;
	}

	if (m_running || m_feedCreated) {
		stop();
	}

	m_apiKey = apiKey;

	QUrl url(urlInput);
	url.setScheme(scheme.toLower());
	QString cleanPath = url.path().trimmed();
	while (cleanPath.endsWith(QLatin1Char('/'))) {
		cleanPath.chop(1);
	}
	url.setPath(cleanPath + QStringLiteral("/feeds"));
	m_feedUrl = url;

	QJsonObject body;
	body.insert(QStringLiteral("protocol"), QString::fromStdString(std::string(magic_enum::enum_name(protocol))));
	body.insert(QStringLiteral("streamKey"), QString::fromStdString(streamId));
	m_requestBody = QJsonDocument(body).toJson(QJsonDocument::Compact);

	stopAvailabilityWatcher();
	++m_generation;
	m_running = true;
	m_streamId = streamId;
	m_readSource.reset();
	m_available = false;
	m_startAttempts = 0;
	sendStartRequest();
}

void RelayConnectionHandler::sendStartRequest() {
	++m_startAttempts;
	m_startPending = true;

	const QPointer<RelayConnectionHandler> self(this);
	const uint64_t generation = m_generation;
	const QUrl feedUrl = m_feedUrl;
	const QByteArray apiKey = m_apiKey;
	const QByteArray requestBody = m_requestBody;
	const std::string streamId = m_streamId;

	runRelayRequest(
		feedUrl, apiKey, RelayMethod::Post, requestBody,
		[self, generation, feedUrl, apiKey, requestBody, streamId](const RelayResponse &response) {
			if (!self || !self->m_running || self->m_generation != generation) {
				if (response.status == 202) {
					runRelayRequest(feedUrl, apiKey, RelayMethod::Delete, requestBody);
				}

				return;
			}

			self->m_startPending = false;

			if (response.status != 202) {
				if (response.status == 409 && self->m_startAttempts < 20) {
					QTimer::singleShot(std::chrono::milliseconds(500), self, [self, generation]() {
						if (self && self->m_running && self->m_generation == generation) {
							self->sendStartRequest();
						}
					});

					return;
				}

				if (response.status == 401) {
					emit self->streamError(
						QString::fromStdString(streamId),
						QStringLiteral(
							"The relay rejected the API key. Check the key in the plugin connection settings."));

					return;
				}

				const std::string &rawDetail = response.error.empty() ? response.body : response.error;
				QString detail = QString::fromStdString(rawDetail);
				const QJsonObject errorBody = QJsonDocument::fromJson(detail.toUtf8()).object();
				if (errorBody.value(QStringLiteral("error")).isString()) {
					detail = errorBody.value(QStringLiteral("error")).toString();
				}
				emit self->streamError(QString::fromStdString(streamId),
						       QStringLiteral("Relay feed request failed (%1): %2")
							       .arg(response.status)
							       .arg(detail.trimmed()));

				return;
			}

			self->m_feedCreated = true;
			const QJsonObject result =
				QJsonDocument::fromJson(QByteArray::fromStdString(response.body)).object();
			const QString link = result.value(QStringLiteral("link")).toString();

			if (link.isEmpty()) {
				emit self->streamError(QString::fromStdString(streamId),
						       QStringLiteral("Relay returned no feed link"));

				return;
			}

			const int readPort = result.value(QStringLiteral("readPort")).toInt();
			const QString readStreamId = result.value(QStringLiteral("readStreamId")).toString();

			if (readPort > 0 && readPort <= 65535 && !readStreamId.isEmpty()) {
				self->m_readSource = SrtReadSource{feedUrl.host().toStdString(),
								   static_cast<uint16_t>(readPort),
								   readStreamId.toStdString()};
			} else {
				obs_log(LOG_WARNING, "Relay did not return an SRT read source for '%s'",
					streamId.c_str());
			}

			emit self->streamReady(QString::fromStdString(streamId), link);

			if (self->m_readSource) {
				self->startAvailabilityWatcher();
			}
		});
}

void RelayConnectionHandler::startAvailabilityWatcher() {
	stopAvailabilityWatcher();

	m_availabilityWatcher = std::make_unique<AvailabilityWatcher>(m_feedUrl);
	AvailabilityWatcher *const watcher = m_availabilityWatcher.get();
	const QPointer<RelayConnectionHandler> self(this);
	const uint64_t generation = m_generation;
	const QUrl feedUrl = m_feedUrl;
	const std::string authHeader = m_apiKey.toStdString();
	const QString streamKey = QString::fromStdString(m_streamId);

	watcher->thread = std::jthread([watcher, self, generation, feedUrl, authHeader, streamKey]() {
		const httplib::Headers headers{{"Authorization", authHeader}};
		auto makeTarget = [&](const bool known) -> std::string {
			QUrl pollUrl(feedUrl);
			QUrlQuery query;
			query.addQueryItem(QStringLiteral("streamKey"), streamKey);
			query.addQueryItem(QStringLiteral("knownAvailable"),
					   known ? QStringLiteral("1") : QStringLiteral("0"));
			query.addQueryItem(QStringLiteral("waitMs"), QString::number(c_longPollWaitMs));
			pollUrl.setQuery(query);
			return pollUrl.path(QUrl::FullyEncoded).toStdString() + "?" +
			       pollUrl.query(QUrl::FullyEncoded).toStdString();
		};
		const std::string targetUnavailable = makeTarget(false);
		const std::string targetAvailable = makeTarget(true);

		const auto reportError = [self, generation, streamKey](const QString &message) {
			QMetaObject::invokeMethod(
				QCoreApplication::instance(),
				[self, generation, streamKey, message]() {
					if (self && self->m_running && self->m_generation == generation) {
						self->setAvailable(false);
						emit self->streamError(streamKey, message);
					}
				},
				Qt::QueuedConnection);
		};

		bool knownAvailable = false;
		std::chrono::milliseconds errorBackoff = c_errorBackoffMin;
		int consecutiveErrors = 0;

		while (!watcher->stopping.load()) {
			const std::string &requestTarget = knownAvailable ? targetAvailable : targetUnavailable;
			const std::chrono::steady_clock::time_point startedAt = std::chrono::steady_clock::now();
			const httplib::Result result = watcher->client.Get(requestTarget, headers);
			const std::chrono::milliseconds elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - startedAt);

			if (watcher->stopping.load()) {
				break;
			}

			if (!result || result->status != 200) {
				++consecutiveErrors;
				if (consecutiveErrors == 1) {
					obs_log(LOG_WARNING, "Relay availability poll failed (status=%d, err=%s)",
						result ? result->status : 0,
						result ? "http" : httplib::to_string(result.error()).c_str());
				}
				if (result && result->status == 401) {
					reportError(QStringLiteral(
						"The relay rejected the API key. Check the key in the plugin connection settings."));
					break;
				}
				if (knownAvailable && consecutiveErrors >= 3) {
					knownAvailable = false;
					QMetaObject::invokeMethod(
						QCoreApplication::instance(),
						[self, generation]() {
							if (self && self->m_running &&
							    self->m_generation == generation) {
								self->setAvailable(false);
							}
						},
						Qt::QueuedConnection);
				}
				watcher->waitBeforeNextRequest(errorBackoff);
				errorBackoff = std::min(errorBackoff * 2, c_errorBackoffMax);
				continue;
			}

			consecutiveErrors = 0;
			errorBackoff = c_errorBackoffMin;

			bool available = false;
			const QJsonArray feeds =
				QJsonDocument::fromJson(QByteArray::fromStdString(result->body)).array();

			for (const QJsonValue feed : feeds) {
				const QJsonObject entry = feed.toObject();

				if (entry.value(QStringLiteral("streamKey")).toString() == streamKey) {
					if (entry.value(QStringLiteral("status")).toString() == QStringLiteral("failed")) {
						reportError(entry.value(QStringLiteral("error")).toString(
							QStringLiteral("Relay feed failed.")));
						return;
					}
					available = entry.value(QStringLiteral("available")).toBool();
					break;
				}
			}

			const bool changed = available != knownAvailable;
			knownAvailable = available;

			if (changed) {
				QMetaObject::invokeMethod(
					QCoreApplication::instance(),
					[self, generation, available]() {
						if (self && self->m_running && self->m_generation == generation) {
							self->setAvailable(available);
						}
					},
					Qt::QueuedConnection);
			} else if (elapsed < c_fastResponseThreshold) {
				// Older relays ignore waitMs and answer immediately; space retries to avoid spinning.
				watcher->waitBeforeNextRequest(c_fallbackPollInterval);
			}
		}
	});
}

void RelayConnectionHandler::stopAvailabilityWatcher() {
	m_availabilityWatcher.reset();
}

void RelayConnectionHandler::setAvailable(const bool available) {
	if (m_available == available) {
		return;
	}

	m_available = available;
	const QString streamId = QString::fromStdString(m_streamId);

	if (available) {
		emit streamAvailable(streamId);
	} else {
		emit streamUnavailable(streamId);
	}
}

void RelayConnectionHandler::stop() {
	if (!m_running && !m_feedCreated) {
		return;
	}

	m_running = false;
	++m_generation;

	stopAvailabilityWatcher();
	m_available = false;

	if (m_startPending) {
		m_startPending = false;

		return;
	}

	if (m_feedCreated) {
		m_feedCreated = false;
		runRelayRequest(m_feedUrl, m_apiKey, RelayMethod::Delete, m_requestBody);
	}
}

uint16_t RelayConnectionHandler::localSrtPort() const {
	return 0;
}

std::optional<SrtReadSource> RelayConnectionHandler::remoteSrtSource() const {
	return m_readSource;
}
