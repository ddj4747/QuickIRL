#include <GoIRL_Process.h>
#include <KillOnCloseJob.h>
#include <PortForwardUtils.h>

#include <obs-module.h>
#include <plugin-support.h>

#include <QByteArray>
#include <QHostAddress>
#include <QStringList>
#include <QTcpServer>
#include <QThread>
#include <format>
#include <util/bmem.h>

std::mutex GoIRL_Process::s_sharedSrtPortsMutex;
std::map<uint16_t, uint16_t> GoIRL_Process::s_sharedSrtPorts;

uint16_t GoIRL_Process::sharedLocalSrtPort(const uint16_t srtlaPort) {
	std::lock_guard<std::mutex> lock(s_sharedSrtPortsMutex);
	if (const auto it = s_sharedSrtPorts.find(srtlaPort); it != s_sharedSrtPorts.end()) {
		return it->second;
	}

	for (int attempt = 0; attempt < c_maxPortProbeAttempts; ++attempt) {
		const uint16_t candidate = PortForwarder::reserveUdpPort();
		if (candidate == 0) {
			return 0;
		}

		QTcpServer tcpProbe;
		if (tcpProbe.listen(QHostAddress::LocalHost, candidate)) {
			tcpProbe.close();
			s_sharedSrtPorts.emplace(srtlaPort, candidate);
			return candidate;
		}

		PortForwarder::releaseUdpPort(candidate);
	}

	return 0;
}

GoIRL_Process::GoIRL_Process(const uint16_t port) : m_port(port) {
	m_localSrtPort = sharedLocalSrtPort(m_port);
}

GoIRL_Process::~GoIRL_Process() {
	if (m_process != nullptr) {
		(void)m_process->disconnect(this);
		KillOnCloseJob::stopAndWait(m_process);
		m_process = nullptr;
	}

	m_localSrtPort = 0;
}

void GoIRL_Process::startServer(const std::string &streamKey) {
	if (QThread::currentThread() != thread()) {
		QMetaObject::invokeMethod(this, [this, streamKey] { startServer(streamKey); }, Qt::QueuedConnection);
		return;
	}

#ifdef WIN32
	char *serverPath = obs_module_file("go-irl.exe");
#else
	char *serverPath = obs_module_file("go-irl");
#endif

	if (serverPath == nullptr) {
		obs_log(LOG_ERROR, "go-irl binary was not found in the plugin data directory");
		emit serverError(ServerError::FailedToStart);
		return;
	}

	if (m_localSrtPort == 0) {
		obs_log(LOG_ERROR, "failed to allocate a local SRT port");
		bfree(serverPath);
		emit serverError(ServerError::FailedToStart);
		return;
	}

	if (m_process != nullptr) {
		terminateProcess();
	}

	m_listening = false;
	m_stderrBuffer.clear();

	const QString pathStr = QString::fromUtf8(serverPath);
	bfree(serverPath);

	m_stopRequested = false;
	m_process = new QProcess(this);
	KillOnCloseJob::attach(m_process);
	connect(m_process, &QProcess::errorOccurred, this, &GoIRL_Process::onProcessErrorOccurred);
	connect(m_process, &QProcess::finished, this, &GoIRL_Process::onProcessFinished);
	connect(m_process, &QProcess::readyReadStandardOutput, this, [this]() {
		if (m_process == nullptr) {
			return;
		}
		const QByteArray output = m_process->readAllStandardOutput().trimmed();
		if (!output.isEmpty())
			obs_log(LOG_INFO, "go-irl: %s", output.constData());
	});
	connect(m_process, &QProcess::readyReadStandardError, this, &GoIRL_Process::readProcessError);

	const QString streamIdArgument = QString::fromUtf8(streamKey.data(), static_cast<qsizetype>(streamKey.size()));
	obs_log(LOG_INFO, "starting go-irl SRTLA on %u, local SRT on %u, stream %s", m_port, m_localSrtPort,
		streamKey.c_str());
	QStringList args{QStringLiteral("-mode=server"),
			 QStringLiteral("-cli"),
			 QStringLiteral("-insecure"),
			 QStringLiteral("-srtla-port=") + QString::number(m_port),
			 QStringLiteral("-srt-port=") + QString::number(m_localSrtPort),
			 QStringLiteral("-streamId=") + streamIdArgument};
#ifndef NDEBUG
	args.append(QStringLiteral("-verbose"));
#endif
	m_process->start(pathStr, args);
}

uint16_t GoIRL_Process::localSrtPort() const {
	return m_localSrtPort;
}

void GoIRL_Process::stopServer() {
	if (QThread::currentThread() != thread()) {
		QMetaObject::invokeMethod(this, [this] { stopServer(); }, Qt::QueuedConnection);
		return;
	}

	if (m_process == nullptr) {
		return;
	}

	m_stopRequested = true;
	KillOnCloseJob::requestStop(m_process);
}

std::string GoIRL_Process::getStreamUrl(const std::string &publicAddress) {
	if (publicAddress.find(':') != std::string::npos && (publicAddress.empty() || publicAddress.front() != '[')) {
		return std::format("srtla://[{}]:{}", publicAddress, m_port);
	}
	return std::format("srtla://{}:{}", publicAddress, m_port);
}

bool GoIRL_Process::running() const {
	return m_process != nullptr && m_process->state() != QProcess::NotRunning;
}

void GoIRL_Process::onProcessErrorOccurred(const QProcess::ProcessError error) {
	if (error != QProcess::FailedToStart) {
		return;
	}

	obs_log(LOG_ERROR, "failed to start go-irl: %s", qUtf8Printable(m_process->errorString()));
	cleanupProcess();
	emit serverError(ServerError::FailedToStart);
}

void GoIRL_Process::readProcessError() {
	if (m_process == nullptr) {
		return;
	}

	m_stderrBuffer.append(m_process->readAllStandardError());
	if (m_stderrBuffer.size() > c_maxStderrBufferBytes) {
		m_stderrBuffer.remove(0, m_stderrBuffer.size() - c_maxStderrBufferBytes);
	}

	qsizetype offset = 0;
	qsizetype newline = 0;
	while ((newline = m_stderrBuffer.indexOf('\n', offset)) >= 0) {
		const QByteArray line = m_stderrBuffer.mid(offset, newline - offset).trimmed();
		offset = newline + 1;
		if (line.isEmpty()) {
			continue;
		}

		obs_log(LOG_INFO, "go-irl: %s", line.constData());
		if (!m_listening && line.contains("Listening on")) {
			m_listening = true;
			emit serverStarted();
		}
	}

	if (offset > 0) {
		if (offset >= m_stderrBuffer.size()) {
			m_stderrBuffer.clear();
		} else {
			m_stderrBuffer.remove(0, offset);
		}
	}
}

void GoIRL_Process::onProcessFinished(const int exitCode, const QProcess::ExitStatus exitStatus) {
	readProcessError();
	const QByteArray trailing = m_stderrBuffer.trimmed();
	m_stderrBuffer.clear();
	if (!trailing.isEmpty()) {
		obs_log(LOG_WARNING, "go-irl: %s", trailing.constData());
	}

	const bool requested = m_stopRequested;
	const bool listening = m_listening;
	m_listening = false;
	obs_log(requested ? LOG_INFO : LOG_ERROR, "go-irl exited with code %d (%s)", exitCode,
		exitStatus == QProcess::NormalExit ? "normal exit" : "crashed");
	cleanupProcess();

	if (!listening && !requested) {
		emit serverError(ServerError::FailedToStart);
		return;
	}

	if (requested) {
		emit serverStopped();
	} else {
		emit serverError(ServerError::Crashed);
	}
}

void GoIRL_Process::terminateProcess() {
	(void)m_process->disconnect(this);
	KillOnCloseJob::stopAndWait(m_process);
	m_process->deleteLater();
	m_process = nullptr;
	m_stopRequested = false;
}

void GoIRL_Process::cleanupProcess() {
	if (m_process == nullptr) {
		return;
	}

	(void)m_process->disconnect(this);
	m_process->deleteLater();
	m_process = nullptr;
	m_stopRequested = false;
}
