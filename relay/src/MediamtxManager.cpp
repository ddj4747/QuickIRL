#include <MediamtxManager.h>
#include <MediaMtxConfig.h>
#include <ProcessStop.h>

#include <QByteArray>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QProcessEnvironment>
#include <QUrl>
#include <QVariant>
#include <QtNetwork/QNetworkReply>

#include <algorithm>
#include <filesystem>
#include <spdlog/spdlog.h>
#include <vector>

#ifdef __linux__
#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>
#endif

static constexpr int c_inputStatusPollMs = 1000;
static constexpr int c_inputStatusTimeoutMs = 2000;
static constexpr int c_apiRequestTimeoutMs = 5000;
static constexpr qsizetype c_maxOutputBufferBytes = 64 * 1024;

MediamtxManager::MediamtxManager(const QString &executablePath, const QString &configPath, const RelayConfig &config)
	: m_executablePath(executablePath),
	  m_configPath(configPath),
	  m_config(config) {
	m_networkAccessManager = new QNetworkAccessManager(this);
	m_inputStatusTimer = new QTimer(this);

	m_inputStatusTimer->setInterval(c_inputStatusPollMs);
	connect(m_inputStatusTimer, &QTimer::timeout, this, &MediamtxManager::pollInputAvailability);
}

MediamtxManager::~MediamtxManager() {
	if (m_process == nullptr) {
		return;
	}

	(void)m_process->disconnect(this);
	process_stop::andWait(m_process);
	m_process = nullptr;
}

void MediamtxManager::startServer() {
	if (m_process != nullptr) {
		return;
	}

	QString error;

	if (!MediaMtxConfig::write(m_configPath, m_config, error)) {
		spdlog::error("failed to write MediaMTX configuration: {}", error.toStdString());
		std::deque<PendingInput> failedPending;
		failedPending.swap(m_pendingInputs);
		emit serverError(ServerError::FailedToStart);
		for (const PendingInput &pending : failedPending) {
			emit inputError(QString::fromStdString(pending.streamId), error);
		}
		return;
	}

	m_stopRequested = false;
	m_apiReady = false;
	m_stdoutBuffer.clear();
	m_process = new QProcess(this);
	m_process->setWorkingDirectory(QFileInfo(m_configPath).absolutePath());

#ifdef __linux__
	const pid_t parentPid = ::getpid();
	m_process->setChildProcessModifier([parentPid]() {
		(void)::prctl(PR_SET_PDEATHSIG, SIGTERM);
		if (::getppid() != parentPid) {
			::_exit(0);
		}
	});
#endif

	QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
	for (const QString &name : environment.keys()) {
		if (name.startsWith(QStringLiteral("MTX_"), Qt::CaseInsensitive))
			environment.remove(name);
	}

	m_process->setProcessEnvironment(environment);

	connect(m_process, &QProcess::started, this, &MediamtxManager::onProcessStarted);
	connect(m_process, &QProcess::errorOccurred, this, &MediamtxManager::onProcessErrorOccurred);
	connect(m_process, &QProcess::finished, this, &MediamtxManager::onProcessFinished);
	connect(m_process, &QProcess::readyReadStandardOutput, this, &MediamtxManager::readProcessOutput);
	connect(m_process, &QProcess::readyReadStandardError, this, [this]() {
		if (m_process == nullptr) {
			return;
		}
		const QByteArray output = m_process->readAllStandardError().trimmed();

		if (!output.isEmpty())
			spdlog::warn("mediamtx: {}", output.constData());
	});

	m_process->start(m_executablePath, {m_configPath});
}

void MediamtxManager::readProcessOutput() {
	if (m_process == nullptr) {
		return;
	}

	m_stdoutBuffer.append(m_process->readAllStandardOutput());
	qsizetype cursor = 0;
	qsizetype newline = 0;

	while ((newline = m_stdoutBuffer.indexOf('\n', cursor)) >= 0) {
		const QByteArray line = m_stdoutBuffer.mid(cursor, newline - cursor).trimmed();
		cursor = newline + 1;

		if (!line.isEmpty()) {
			handleOutputLine(line);
		}
	}

	if (cursor > 0) {
		m_stdoutBuffer.remove(0, cursor);
	}

	if (m_stdoutBuffer.size() > c_maxOutputBufferBytes) {
		m_stdoutBuffer.clear();
	}
}

void MediamtxManager::handleOutputLine(const QByteArray &line) {
	spdlog::info("mediamtx: {}", line.constData());

	if (!m_apiReady && line.contains("[API] started with listener")) {
		m_apiReady = true;
		emit serverStarted();
		flushPendingInputs();
		updateStatusTimerState();
		return;
	}

	static const QByteArray pathPrefix("[path ");
	static const QByteArray availableMarker("] stream is available");
	const qsizetype pathStart = line.indexOf(pathPrefix);

	if (pathStart >= 0) {
		const qsizetype nameStart = pathStart + pathPrefix.size();
		const qsizetype markerPos = line.indexOf(availableMarker, nameStart);

		if (markerPos > nameStart) {
			const QString mediaPath = QString::fromUtf8(line.mid(nameStart, markerPos - nameStart));

			for (const std::pair<const std::string, TrackedInput> &entry : m_inputs) {
				if (entry.second.mediaPath == mediaPath) {
					setInputAvailability(entry.first, true);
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
	const std::map<std::string, TrackedInput>::iterator input = m_inputs.find(streamId);

	if (input == m_inputs.end() || input->second.available == available) {
		return;
	}

	input->second.available = available;
	++m_statusPollGeneration;
	emit available ? inputAvailable(QString::fromStdString(streamId))
		       : inputUnavailable(QString::fromStdString(streamId));
}

void MediamtxManager::updateStatusTimerState() {
	if (m_inputStatusTimer == nullptr) {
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

void MediamtxManager::stopServer() {
	if (m_process == nullptr) {
		return;
	}

	m_stopRequested = true;
	process_stop::request(m_process);
}

bool MediamtxManager::running() const {
	return m_process != nullptr && m_process->state() == QProcess::Running;
}

bool MediamtxManager::ready() const {
	return running() && m_apiReady;
}

void MediamtxManager::onProcessStarted() {}

void MediamtxManager::onProcessErrorOccurred(const QProcess::ProcessError error) {
	if (error != QProcess::FailedToStart) {
		return;
	}

	spdlog::error("failed to start mediamtx: {}", qUtf8Printable(m_process->errorString()));
	cleanupProcess();
	emit serverError(ServerError::FailedToStart);
}

void MediamtxManager::onProcessFinished(const int exitCode, const QProcess::ExitStatus exitStatus) {
	readProcessOutput();
	if (m_process != nullptr) {
		const QByteArray trailingErr = m_process->readAllStandardError().trimmed();
		if (!trailingErr.isEmpty()) {
			spdlog::warn("mediamtx: {}", trailingErr.constData());
		}
	}
	const QByteArray trailingOut = m_stdoutBuffer.trimmed();
	m_stdoutBuffer.clear();
	if (!trailingOut.isEmpty()) {
		spdlog::info("mediamtx: {}", trailingOut.constData());
	}

	const bool requested = m_stopRequested;

	spdlog::log(requested ? spdlog::level::info : spdlog::level::err, "mediamtx exited with code {} ({})", exitCode,
		    exitStatus == QProcess::NormalExit ? "normal exit" : "crashed");
	cleanupProcess();

	if (requested) {
		emit serverStopped();
	} else {
		emit serverError(ServerError::Crashed);
	}
}

void MediamtxManager::terminateProcess() {
	(void)m_process->disconnect(this);
	process_stop::andWait(m_process);
	m_process->deleteLater();
	m_process = nullptr;
	m_stopRequested = false;
	updateStatusTimerState();
}

void MediamtxManager::cleanupProcess() {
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
	++m_processGeneration;
	m_pendingInputs.clear();
	m_inputs.clear();
	m_inFlightAdds.clear();
	updateStatusTimerState();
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
	const QString name = QString::fromStdString(streamId);

	return protocol == StreamProtocol::RTMP ? QStringLiteral("app/%1").arg(name) : name;
}

QString MediamtxManager::readStreamId(const std::string &streamId, const StreamProtocol protocol) {
	return QStringLiteral("read:") + pathName(streamId, protocol);
}

QString MediamtxManager::publishLink(const std::string &streamId, const StreamProtocol protocol,
				     const std::string &host) const {
	const QString mediaPath = pathName(streamId, protocol);
	const QString encodedPathName = QString::fromLatin1(QUrl::toPercentEncoding(mediaPath));
	const QString hostName = QString::fromStdString(host);
	const QString address = hostName.contains(QLatin1Char(':')) ? QStringLiteral("[%1]").arg(hostName) : hostName;

	switch (protocol) {
	case StreamProtocol::RTSP:
		return QString("rtsp://%1:%2/%3").arg(address).arg(m_config.rtspPort).arg(encodedPathName);
	case StreamProtocol::RTMP:
		return QString("rtmp://%1:%2/app/%3")
			.arg(address)
			.arg(m_config.rtmpPort)
			.arg(QString::fromLatin1(QUrl::toPercentEncoding(QString::fromStdString(streamId))));
	case StreamProtocol::SRT:
		return QString("srt://%1:%2?streamid=publish:%3")
			.arg(address)
			.arg(m_config.srtPort)
			.arg(encodedPathName);
	case StreamProtocol::WebRTC:
		return QString("http://%1:%2/%3/whip").arg(address).arg(m_config.webRtcPort).arg(encodedPathName);
	case StreamProtocol::MoQ:
		return QString("https://%1:%2/%3/publish").arg(address).arg(m_config.moqPort).arg(encodedPathName);
	case StreamProtocol::SRTLA:
		return QString("srtla://%1:%2").arg(address).arg(m_config.srtlaPort);
	default:
		return {};
	}
}

void MediamtxManager::addInputWhenReady(const std::string &streamId, const StreamProtocol protocol,
					const std::string &ip) {
	const QString qname = QString::fromStdString(streamId);
	QJsonObject body;

	body["source"] = "publisher";

	const QString publishUrl = publishLink(streamId, protocol, ip);
	const QString mediaPath = pathName(streamId, protocol);
	const QString encodedPathName = QString::fromLatin1(QUrl::toPercentEncoding(mediaPath));

	if (publishUrl.isEmpty() || protocol == StreamProtocol::SRTLA) {
		emit inputError(qname, QStringLiteral("Unsupported protocol"));
		return;
	}

	const QUrl requestUrl =
		QString("http://127.0.0.1:%1/v3/config/paths/add/%2").arg(m_config.mediaApiPort).arg(encodedPathName);

	QNetworkRequest request(requestUrl);
	request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
	request.setTransferTimeout(c_apiRequestTimeoutMs);

	m_inFlightAdds.insert(streamId);
	const QJsonDocument doc(body);
	QNetworkReply *const reply = m_networkAccessManager->sendCustomRequest(request, "POST", doc.toJson());

	connect(reply, &QNetworkReply::finished, this, [this, reply, qname, publishUrl, streamId, protocol, mediaPath, process = m_processGeneration]() {
		if (process != m_processGeneration) {
			reply->deleteLater();
			return;
		}

		const bool stillWanted = m_inFlightAdds.erase(streamId) > 0;
		const QVariant status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);

		if (reply->error() != QNetworkReply::NoError || !status.isValid() || status.toInt() / 100 != 2) {
			const QString error = reply->error() != QNetworkReply::NoError
						      ? reply->errorString()
						      : QStringLiteral("HTTP %1").arg(status.toInt());

			spdlog::error("failed to add MediaMTX input '{}': {}", qUtf8Printable(qname),
				      qUtf8Printable(error));
			if (stillWanted) {
				emit inputError(qname, error);
			}
		} else if (!stillWanted) {
			if (ready()) {
				removeInput(streamId, protocol);
			}
		} else {
			m_inputs.insert_or_assign(streamId, TrackedInput{protocol, mediaPath, false});
			++m_statusPollGeneration;
			updateStatusTimerState();
			emit inputAdded(qname, publishUrl);
			pollInputAvailability();
		}

		reply->deleteLater();
	});
}

void MediamtxManager::removeInput(const std::string &name, const StreamProtocol protocol) {
	const QString qname = QString::fromStdString(name);

	std::erase_if(m_pendingInputs, [&name](const PendingInput &input) { return input.streamId == name; });
	m_inFlightAdds.erase(name);
	m_inputs.erase(name);
	++m_statusPollGeneration;
	updateStatusTimerState();

	if (!running()) {
		return;
	}

	if (!ready()) {
		return;
	}

	const QString encodedPathName = QString::fromLatin1(QUrl::toPercentEncoding(pathName(name, protocol)));
	const QUrl requestUrl =
		QString("http://127.0.0.1:%1/v3/config/paths/delete/%2").arg(m_config.mediaApiPort).arg(encodedPathName);

	QNetworkRequest request(requestUrl);
	request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
	request.setTransferTimeout(c_apiRequestTimeoutMs);

	QNetworkReply *const reply = m_networkAccessManager->sendCustomRequest(request, "DELETE");

	connect(reply, &QNetworkReply::finished, this, [this, reply, qname, process = m_processGeneration]() {
		if (process != m_processGeneration) {
			reply->deleteLater();
			return;
		}

		const QVariant status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);

		if (reply->error() != QNetworkReply::NoError || !status.isValid() || status.toInt() / 100 != 2) {
			const QString error = reply->error() != QNetworkReply::NoError
						      ? reply->errorString()
						      : QStringLiteral("HTTP %1").arg(status.toInt());

			spdlog::error("failed to remove MediaMTX input '{}': {}", qUtf8Printable(qname),
				      qUtf8Printable(error));
			emit inputError(qname, error);
		} else {
			emit inputRemoved(qname);
		}

		reply->deleteLater();
	});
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
	QNetworkRequest request(
		QUrl(QString("http://127.0.0.1:%1/v3/paths/list?itemsPerPage=1000").arg(m_config.mediaApiPort)));
	request.setTransferTimeout(c_inputStatusTimeoutMs);
	QNetworkReply *const reply = m_networkAccessManager->get(request);

	connect(reply, &QNetworkReply::finished, this, [this, reply, generation, process = m_processGeneration]() {
		if (process != m_processGeneration) {
			reply->deleteLater();
			return;
		}

		m_statusPollPending = false;
		const bool recheck = m_statusPollDirty;
		m_statusPollDirty = false;

		const QVariant status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
		if (reply->error() != QNetworkReply::NoError || !status.isValid() || status.toInt() / 100 != 2 ||
		    generation != m_statusPollGeneration) {
			reply->deleteLater();
			if (recheck) {
				pollInputAvailability();
			}
			return;
		}

		QJsonParseError parseError;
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

		for (const std::pair<const std::string, TrackedInput> &entry : m_inputs) {
			const std::map<QString, bool>::const_iterator found =
				availabilityByPath.find(entry.second.mediaPath);
			const bool available = found != availabilityByPath.end() && found->second;

			if (available != entry.second.available) {
				transitions.emplace_back(entry.first, available);
			}
		}

		for (const std::pair<std::string, bool> &transition : transitions) {
			setInputAvailability(transition.first, transition.second);
		}

		if (recheck) {
			pollInputAvailability();
		}
	});
}
