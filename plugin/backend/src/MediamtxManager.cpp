#include <MediamtxManager.h>
#include <KillOnCloseJob.h>
#include <obs-helpers.h>

#include <obs-module.h>
#include <plugin-support.h>
#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QUrl>
#include <QVariant>
#include <QtNetwork/QNetworkReply>

#include <algorithm>
#include <util/bmem.h>
#include <vector>

static constexpr int c_inputStatusPollMs = 5000;
static constexpr int c_inputStatusTimeoutMs = 2000;
static constexpr qsizetype c_maxOutputBufferBytes = 64 * 1024;

MediamtxManager::MediamtxManager() {
	m_networkAccessManager = new QNetworkAccessManager(this);
	m_inputStatusTimer = new QTimer(this);
	m_inputStatusTimer->setInterval(c_inputStatusPollMs);
	connect(m_inputStatusTimer, &QTimer::timeout, this, &MediamtxManager::pollInputAvailability);
}

MediamtxManager::~MediamtxManager() {
	if (m_inputStatusTimer) {
		m_inputStatusTimer->stop();
	}

	if (m_process == nullptr) {
		return;
	}

	(void)m_process->disconnect(this);
	stopProcessAndWait(m_process);
	m_process = nullptr;
}

void MediamtxManager::updateStatusTimerState() {
	if (!m_inputStatusTimer) {
		return;
	}

	if (ready() && !m_inputs.empty()) {
		if (!m_inputStatusTimer->isActive()) {
			m_inputStatusTimer->start();
		}
	} else if (m_inputStatusTimer->isActive()) {
		m_inputStatusTimer->stop();
	}
}

void MediamtxManager::startServer() {
	if (m_process != nullptr) {
		return;
	}

#ifdef WIN32
	char *serverPath = obs_module_file("mediamtx.exe");
#else
	char *serverPath = obs_module_file("mediamtx");
#endif

	if (serverPath == nullptr) {
		obs_log(LOG_ERROR, "mediamtx binary was not found in the plugin data directory");
		emit serverError(ServerError::FailedToStart);
		return;
	}

	const QString pathStr = QString::fromUtf8(serverPath);
	const QString configStr = QFileInfo(pathStr).dir().filePath(QStringLiteral("mediamtx.yml"));
	bfree(serverPath);

	m_stopRequested = false;
	m_apiReady = false;
	m_stdoutBuffer.clear();
	m_process = new QProcess(this);
	attachToKillOnCloseJob(m_process);
	connect(m_process, &QProcess::errorOccurred, this, &MediamtxManager::onProcessErrorOccurred);
	connect(m_process, &QProcess::finished, this, &MediamtxManager::onProcessFinished);
	connect(m_process, &QProcess::readyReadStandardOutput, this, &MediamtxManager::readProcessOutput);
	connect(m_process, &QProcess::readyReadStandardError, this, [this]() {
		if (m_process == nullptr) {
			return;
		}
		const QByteArray output = m_process->readAllStandardError().trimmed();
		if (!output.isEmpty())
			obs_log(LOG_WARNING, "mediamtx: %s", output.constData());
	});
	m_process->start(pathStr, {configStr});
}

void MediamtxManager::readProcessOutput() {
	if (m_process == nullptr) {
		return;
	}

	m_stdoutBuffer.append(m_process->readAllStandardOutput());
	if (m_stdoutBuffer.size() > c_maxOutputBufferBytes) {
		m_stdoutBuffer.remove(0, m_stdoutBuffer.size() - c_maxOutputBufferBytes);
	}

	qsizetype offset = 0;
	qsizetype newline = 0;
	while ((newline = m_stdoutBuffer.indexOf('\n', offset)) >= 0) {
		const QByteArray line = m_stdoutBuffer.mid(offset, newline - offset).trimmed();
		offset = newline + 1;
		if (!line.isEmpty()) {
			handleOutputLine(line);
		}
	}

	if (offset > 0) {
		if (offset >= m_stdoutBuffer.size()) {
			m_stdoutBuffer.clear();
		} else {
			m_stdoutBuffer.remove(0, offset);
		}
	}
}

void MediamtxManager::handleOutputLine(const QByteArray &line) {
	obs_log(LOG_INFO, "mediamtx: %s", line.constData());

	if (!m_apiReady && line.contains("[API] started with listener")) {
		m_apiReady = true;
		emit serverStarted();
		flushPendingInputs();
		updateStatusTimerState();
		return;
	}

	// MediaMTX logs "[path <name>] stream is available..." the moment a publisher's tracks are ready.
	static const QByteArray pathPrefix("[path ");
	static const QByteArray availableMarker("] stream is available");
	const qsizetype pathStart = line.indexOf(pathPrefix);
	if (pathStart >= 0) {
		const qsizetype nameStart = pathStart + pathPrefix.size();
		const qsizetype markerPos = line.indexOf(availableMarker, nameStart);
		if (markerPos > nameStart) {
			const QString mediaPath = QString::fromUtf8(line.constData() + nameStart,
								    markerPos - nameStart);
			for (const auto &[streamId, entry] : m_inputs) {
				if (entry.mediaPath == mediaPath) {
					setInputAvailability(streamId, true);
					return;
				}
			}
		}
	}

	if (!m_inputs.empty() && (line.contains("] closed:") || line.contains("] destroyed:") ||
				  line.contains("stream is not available") || line.contains("is offline"))) {
		pollInputAvailability();
	}
}

void MediamtxManager::setInputAvailability(const std::string &streamId, const bool available) {
	const auto input = m_inputs.find(streamId);
	if (input == m_inputs.end() || input->second.available == available) {
		return;
	}

	input->second.available = available;
	++m_statusPollGeneration;
	obs_log(LOG_INFO, "MediaMTX path '%s' is %s", streamId.c_str(), available ? "available" : "unavailable");
	emit available ? inputAvailable(obs_helpers::fromStdString(streamId))
		       : inputUnavailable(obs_helpers::fromStdString(streamId));
}

void MediamtxManager::stopServer() {
	if (m_process == nullptr) {
		return;
	}

	m_stopRequested = true;
	updateStatusTimerState();
	requestProcessStop(m_process);
}

bool MediamtxManager::running() const {
	return m_process != nullptr && m_process->state() != QProcess::NotRunning;
}

bool MediamtxManager::ready() const {
	return m_process != nullptr && m_process->state() == QProcess::Running && m_apiReady;
}

void MediamtxManager::onProcessErrorOccurred(const QProcess::ProcessError error) {
	if (error != QProcess::FailedToStart) {
		return;
	}

	obs_log(LOG_ERROR, "failed to start mediamtx: %s", qUtf8Printable(m_process->errorString()));
	cleanupProcess();
	emit serverError(ServerError::FailedToStart);
}

void MediamtxManager::onProcessFinished(const int exitCode, const QProcess::ExitStatus exitStatus) {
	readProcessOutput();
	if (m_process != nullptr) {
		const QByteArray errOut = m_process->readAllStandardError().trimmed();
		if (!errOut.isEmpty()) {
			obs_log(LOG_WARNING, "mediamtx: %s", errOut.constData());
		}
	}
	const QByteArray trailing = m_stdoutBuffer.trimmed();
	m_stdoutBuffer.clear();
	if (!trailing.isEmpty()) {
		obs_log(LOG_INFO, "mediamtx: %s", trailing.constData());
	}

	const bool requested = m_stopRequested;
	obs_log(requested ? LOG_INFO : LOG_ERROR, "mediamtx exited with code %d (%s)", exitCode,
		exitStatus == QProcess::NormalExit ? "normal exit" : "crashed");
	cleanupProcess();

	if (requested) {
		emit serverStopped();
	} else {
		emit serverError(ServerError::Crashed);
	}
}

void MediamtxManager::cleanupProcess() {
	if (m_inputStatusTimer) {
		m_inputStatusTimer->stop();
	}

	if (m_process == nullptr) {
		return;
	}

	(void)m_process->disconnect(this);
	m_process->deleteLater();
	m_process = nullptr;
	m_stdoutBuffer.clear();
	m_stopRequested = false;
	m_apiReady = false;
	m_statusPollPending = false;
	m_statusPollDirty = false;
	++m_statusPollGeneration;
	m_pendingInputs.clear();
	m_inFlightAdds.clear();
	m_inputs.clear();
}

bool MediamtxManager::supportedPullUrl(const QString &value) {
	const QUrl url(value.trimmed(), QUrl::StrictMode);
	const QString scheme = url.scheme().toLower();
	static const QStringList schemes = {"rtsp", "rtsps", "rtsp+http",  "rtsps+http", "rtsp+ws", "rtsps+ws",
					    "rtmp", "rtmps", "http",       "https",      "srt",     "moqt",
					    "whep", "wheps", "udp+mpegts", "udp+rtp"};

	return url.isValid() && !url.host().isEmpty() && schemes.contains(scheme);
}

void MediamtxManager::addInput(const std::string &streamId, const StreamProtocol protocol, const std::string &ip) {
	if (!running()) {
		m_pendingInputs.push_back({streamId, protocol, ip});
		startServer();
		return;
	}

	if (!ready()) {
		m_pendingInputs.push_back({streamId, protocol, ip});
		return;
	}

	addInputWhenReady(streamId, protocol, ip);
}

void MediamtxManager::flushPendingInputs() {
	while (!m_pendingInputs.empty()) {
		const PendingInput input = std::move(m_pendingInputs.front());
		m_pendingInputs.pop_front();
		addInputWhenReady(input.streamId, input.protocol, input.ip);
	}
}

QString MediamtxManager::pathName(const std::string &streamId, const StreamProtocol protocol) {
	const QString name = obs_helpers::fromStdString(streamId);
	return protocol == StreamProtocol::RTMP ? QStringLiteral("app/%1").arg(name) : name;
}

void MediamtxManager::addInputWhenReady(const std::string &streamId, const StreamProtocol protocol,
					const std::string &ip) {
	const QString qname = obs_helpers::fromStdString(streamId);
	QJsonObject body;
	body["source"] = protocol == StreamProtocol::Pull ? obs_helpers::fromStdString(ip)
							  : QStringLiteral("publisher");

	QString publishUrl;
	const QString mediaPath = pathName(streamId, protocol);
	const QString encodedPathName = QString::fromLatin1(QUrl::toPercentEncoding(mediaPath));

	if (protocol == StreamProtocol::Pull) {
		obs_log(LOG_INFO, "Adding MediaMTX pull path '%s'", qUtf8Printable(qname));
		publishUrl = obs_helpers::fromStdString(ip);

		if (!supportedPullUrl(publishUrl)) {
			emit inputError(qname, QStringLiteral("Unsupported or invalid pull URL"));
			return;
		}

		body["sourceOnDemand"] = false;
	} else {
		QHostAddress address;

		if (!address.setAddress(obs_helpers::fromStdString(ip)) || !address.scopeId().isEmpty()) {
			emit inputError(qname, QStringLiteral("Invalid public IP address"));
			return;
		}

		const QString ipStr = address.protocol() == QAbstractSocket::IPv6Protocol
					      ? QStringLiteral("[") + address.toString() + QStringLiteral("]")
					      : address.toString();

		switch (protocol) {
		case StreamProtocol::RTSP:
			publishUrl = QString("rtsp://%1:8554/%2").arg(ipStr).arg(mediaPath);
			break;
		case StreamProtocol::RTMP:
			publishUrl = QString("rtmp://%1:1935/%2").arg(ipStr).arg(mediaPath);
			break;
		case StreamProtocol::SRT:
			publishUrl = QString("srt://%1:8890?streamid=publish:%2").arg(ipStr).arg(encodedPathName);
			break;
		case StreamProtocol::WebRTC:
			publishUrl = QString("http://%1:8889/%2/whip").arg(ipStr).arg(mediaPath);
			break;
		case StreamProtocol::MoQ:
			publishUrl = QString("https://%1:8892/%2/publish").arg(ipStr).arg(mediaPath);
			break;
		default:
			emit inputError(qname, QStringLiteral("Unsupported protocol"));
			return;
		}
	}

	const QUrl requestUrl = QString("http://127.0.0.1:9997/v3/config/paths/add/%1").arg(encodedPathName);

	QNetworkRequest request(requestUrl);
	request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
	request.setTransferTimeout(c_inputStatusTimeoutMs);

	m_inFlightAdds.insert(streamId);

	const QJsonDocument doc(body);
	QNetworkReply *reply =
		m_networkAccessManager->sendCustomRequest(request, "POST", doc.toJson(QJsonDocument::Compact));
	connect(reply, &QNetworkReply::finished, this,
		[this, reply, qname, publishUrl, streamId, protocol, mediaPath]() {
			const bool stillWanted = m_inFlightAdds.erase(streamId) > 0;
			const QVariant status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
			const bool ok =
				reply->error() == QNetworkReply::NoError && status.isValid() && status.toInt() / 100 == 2;
			if (!stillWanted) {
				if (ok && ready()) {
					// The owner may already be stopping. Still emit inputRemoved so
					// FeedContext can finish its stopping transition.
					sendDeleteRequest(streamId, protocol, true);
				}
				reply->deleteLater();
				return;
			}

			if (!ok) {
				const QString error = reply->error() != QNetworkReply::NoError
							      ? reply->errorString()
							      : QStringLiteral("HTTP %1").arg(status.toInt());
				obs_log(LOG_ERROR, "failed to add MediaMTX input '%s': %s", qUtf8Printable(qname),
					qUtf8Printable(error));
				emit inputError(qname, error);
			} else {
				m_inputs.insert_or_assign(streamId, InputEntry{protocol, mediaPath, false});
				++m_statusPollGeneration;
				updateStatusTimerState();
				emit inputAdded(qname, publishUrl);
				pollInputAvailability();
			}
			reply->deleteLater();
		});
}

void MediamtxManager::sendDeleteRequest(const std::string &name, const StreamProtocol protocol,
					const bool emitRemovedSignal) {
	const QString qname = obs_helpers::fromStdString(name);
	const QString encodedPathName = QString::fromLatin1(QUrl::toPercentEncoding(pathName(name, protocol)));
	const QUrl requestUrl = QString("http://127.0.0.1:9997/v3/config/paths/delete/%1").arg(encodedPathName);

	QNetworkRequest request(requestUrl);
	request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
	request.setTransferTimeout(c_inputStatusTimeoutMs);

	QNetworkReply *reply = m_networkAccessManager->sendCustomRequest(request, "DELETE");
	connect(reply, &QNetworkReply::finished, this, [this, reply, qname, emitRemovedSignal]() {
		const QVariant status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
		if (reply->error() != QNetworkReply::NoError || !status.isValid() || status.toInt() / 100 != 2) {
			if (emitRemovedSignal) {
				const QString error = reply->error() != QNetworkReply::NoError
							      ? reply->errorString()
							      : QStringLiteral("HTTP %1").arg(status.toInt());
				obs_log(LOG_ERROR, "failed to remove MediaMTX input '%s': %s", qUtf8Printable(qname),
					qUtf8Printable(error));
				emit inputError(qname, error);
			}
		} else if (emitRemovedSignal) {
			emit inputRemoved(qname);
		}
		reply->deleteLater();
	});
}

void MediamtxManager::removeInput(const std::string &name, const StreamProtocol protocol) {
	std::erase_if(m_pendingInputs, [&name](const PendingInput &input) { return input.streamId == name; });
	const bool wasInFlight = m_inFlightAdds.erase(name) > 0;
	const bool existed = m_inputs.erase(name) > 0;
	++m_statusPollGeneration;
	updateStatusTimerState();

	if (!ready() || (!existed && wasInFlight)) {
		return;
	}

	sendDeleteRequest(name, protocol, true);
}

void MediamtxManager::pollInputAvailability() {
	if (!ready() || m_inputs.empty()) {
		updateStatusTimerState();
		return;
	}

	if (m_statusPollPending) {
		m_statusPollDirty = true;
		return;
	}

	m_statusPollPending = true;
	m_statusPollDirty = false;
	const uint64_t generation = m_statusPollGeneration;
	QNetworkRequest request(QUrl(QStringLiteral("http://127.0.0.1:9997/v3/paths/list?itemsPerPage=1000")));
	request.setTransferTimeout(c_inputStatusTimeoutMs);
	QNetworkReply *const reply = m_networkAccessManager->get(request);
	connect(reply, &QNetworkReply::finished, this, [this, reply, generation]() {
		m_statusPollPending = false;
		const bool recheck = m_statusPollDirty;
		m_statusPollDirty = false;

		const QVariant status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
		const bool httpOk =
			reply->error() == QNetworkReply::NoError && status.isValid() && status.toInt() / 100 == 2;
		if (!httpOk || generation != m_statusPollGeneration) {
			reply->deleteLater();
			if (recheck) {
				pollInputAvailability();
			}
			return;
		}

		QJsonParseError parseError{};
		const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll(), &parseError);
		reply->deleteLater();
		if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
			if (recheck) {
				pollInputAvailability();
			}
			return;
		}

		const QJsonArray items = doc.object().value("items").toArray();
		std::map<QString, bool> availabilityByPath;
		for (const QJsonValue itemValue : items) {
			const QJsonObject item = itemValue.toObject();
			availabilityByPath.emplace(item.value("name").toString(), item.value("available").toBool());
		}

		std::vector<std::pair<std::string, bool>> transitions;
		for (const auto &[streamId, entry] : m_inputs) {
			const auto found = availabilityByPath.find(entry.mediaPath);
			const bool available = found != availabilityByPath.end() && found->second;
			if (available != entry.available) {
				transitions.emplace_back(streamId, available);
			}
		}

		for (const auto &[streamId, available] : transitions) {
			setInputAvailability(streamId, available);
		}

		if (recheck) {
			pollInputAvailability();
		}
	});
}
