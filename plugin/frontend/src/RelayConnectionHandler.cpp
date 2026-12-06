#define CPPHTTPLIB_OPENSSL_SUPPORT

#include <RelayConnectionHandler.h>
#include <PluginFrontend.h>
#include <plugin-support.h>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRegularExpression>
#include <QThreadPool>
#include <QTimer>
#include <httplib/httplib.h>
#include <magic_enum/magic_enum.hpp>
#include <chrono>
#include <functional>

namespace {
enum class RelayMethod { Get, Post, Delete };

struct RelayResponse {
	int status{0};
	std::string body;
	std::string error;
};

// OBS ships Qt without TLS backends, so QNetworkAccessManager cannot do HTTPS there.
RelayResponse sendRelayRequest(const QUrl &url, const QByteArray &apiKey, const RelayMethod method,
			       const QByteArray &body) {
	const std::string origin =
		url.adjusted(QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment | QUrl::RemoveUserInfo)
			.toString()
			.toStdString();
	httplib::Client client(origin);
	client.enable_server_certificate_verification(false);
	client.enable_server_hostname_verification(false);
	client.set_connection_timeout(std::chrono::seconds(10));
	client.set_read_timeout(std::chrono::seconds(10));
	client.set_write_timeout(std::chrono::seconds(10));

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

RelayConnectionHandler::~RelayConnectionHandler() {
	stop();
}

void RelayConnectionHandler::start(const std::string &streamId, const StreamProtocol protocol) {
	obs_data_t *const settings = PluginFrontend::acquireSettingsObject();
	QString relayAddress = QString::fromUtf8(obs_data_get_string(settings, "relayServerUrl")).trimmed();
	m_apiKey = QByteArray(obs_data_get_string(settings, "relayServerApiKey")).trimmed();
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

	if (m_apiKey.isEmpty()) {
		emit streamError(QString::fromStdString(streamId),
				 QStringLiteral("Enter the relay server API key in the plugin connection settings."));

		return;
	}

	QUrl url(urlInput);
	url.setScheme(scheme.toLower());
	url.setPath(url.path().trimmed().remove(QRegularExpression(QStringLiteral("/+$"))) + QStringLiteral("/feeds"));
	m_feedUrl = url;

	QJsonObject body;
	body.insert(QStringLiteral("protocol"), QString::fromStdString(std::string(magic_enum::enum_name(protocol))));
	body.insert(QStringLiteral("streamKey"), QString::fromStdString(streamId));
	m_requestBody = QJsonDocument(body).toJson(QJsonDocument::Compact);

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

				const std::string &detail = response.error.empty() ? response.body : response.error;
				emit self->streamError(QString::fromStdString(streamId),
						       QStringLiteral("Relay feed request failed (%1): %2")
							       .arg(response.status)
							       .arg(QString::fromStdString(detail).trimmed()));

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
				if (!self->m_pollTimer) {
					self->m_pollTimer = new QTimer(self);
					self->m_pollTimer->setInterval(1000);
					connect(self->m_pollTimer, &QTimer::timeout, self,
						&RelayConnectionHandler::pollAvailability);
				}

				self->m_pollTimer->start();
				self->pollAvailability();
			}
		});
}

void RelayConnectionHandler::pollAvailability() {
	if (!m_running || !m_feedCreated || m_pollPending) {
		return;
	}

	m_pollPending = true;
	const QPointer<RelayConnectionHandler> self(this);
	const uint64_t generation = m_generation;
	const QString streamKey = QString::fromStdString(m_streamId);

	runRelayRequest(m_feedUrl, m_apiKey, RelayMethod::Get, {},
			[self, generation, streamKey](const RelayResponse &response) {
				if (!self) {
					return;
				}

				self->m_pollPending = false;

				if (!self->m_running || self->m_generation != generation || response.status != 200) {
					return;
				}

				bool available = false;
				const QJsonArray feeds =
					QJsonDocument::fromJson(QByteArray::fromStdString(response.body)).array();

				for (const QJsonValue &feed : feeds) {
					const QJsonObject entry = feed.toObject();

					if (entry.value(QStringLiteral("streamKey")).toString() == streamKey) {
						available = entry.value(QStringLiteral("available")).toBool();
						break;
					}
				}

				self->setAvailable(available);
			});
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
	if (!m_running) {
		return;
	}

	m_running = false;
	++m_generation;

	if (m_pollTimer) {
		m_pollTimer->stop();
	}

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
