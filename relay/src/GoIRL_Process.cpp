#include <GoIRL_Process.h>
#include <ProcessStop.h>

#include <QByteArray>
#include <QStringList>
#include <QThread>
#include <format>
#include <spdlog/spdlog.h>

#ifdef __linux__
#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>
#endif

static constexpr qsizetype c_maxOutputBufferBytes = 64 * 1024;

GoIRL_Process::GoIRL_Process(const uint16_t port, const uint16_t srtPort, const QString &executablePath)
	: m_executablePath(executablePath),
	  m_port(port),
	  m_localSrtPort(srtPort) {}

GoIRL_Process::~GoIRL_Process() {
	if (m_process != nullptr) {
		terminateProcess();
	}
}

void GoIRL_Process::startServer(const std::string &streamKey) {
	if (QThread::currentThread() != thread()) {
		QMetaObject::invokeMethod(this, [this, streamKey] { startServer(streamKey); }, Qt::QueuedConnection);
		return;
	}

	if (m_localSrtPort == 0) {
		spdlog::error("go-irl SRT port is not configured");
		emit serverError(ServerError::FailedToStart);
		return;
	}

	if (m_process != nullptr) {
		terminateProcess();
	}

	m_listening = false;
	m_stderrBuffer.clear();

	m_stopRequested = false;
	m_process = new QProcess(this);

#ifdef __linux__
	const pid_t parentPid = ::getpid();
	m_process->setChildProcessModifier([parentPid]() {
		(void)::prctl(PR_SET_PDEATHSIG, SIGTERM);
		if (::getppid() != parentPid) {
			::_exit(0);
		}
	});
#endif

	connect(m_process, &QProcess::errorOccurred, this, &GoIRL_Process::onProcessErrorOccurred);
	connect(m_process, &QProcess::finished, this, &GoIRL_Process::onProcessFinished);
	connect(m_process, &QProcess::readyReadStandardOutput, this, [this]() {
		if (m_process == nullptr) {
			return;
		}
		const QByteArray output = m_process->readAllStandardOutput().trimmed();

		if (!output.isEmpty())
			spdlog::info("go-irl: {}", output.constData());
	});
	connect(m_process, &QProcess::readyReadStandardError, this, &GoIRL_Process::readProcessError);

	const QString streamIdArgument = QString::fromUtf8(streamKey.data(), static_cast<qsizetype>(streamKey.size()));

	QStringList arguments{QStringLiteral("-mode=server"), QStringLiteral("-cli"), QStringLiteral("-insecure")};
#ifndef NDEBUG
	arguments << QStringLiteral("-verbose");
#endif
	arguments << (QStringLiteral("-srtla-port=") + QString::number(m_port))
		  << (QStringLiteral("-srt-port=") + QString::number(m_localSrtPort))
		  << (QStringLiteral("-streamId=") + streamIdArgument);

	spdlog::info("starting go-irl SRTLA on {}, SRT downstream on {}", m_port, m_localSrtPort);
	m_process->start(m_executablePath, arguments);
}

uint16_t GoIRL_Process::localSrtPort() const {
	return m_localSrtPort;
}

void GoIRL_Process::stopServer() {
	if (QThread::currentThread() != thread()) {
		QMetaObject::invokeMethod(this, [this] { stopServer(); }, Qt::QueuedConnection);
		return;
	}

	if (m_process == nullptr || m_stopRequested) {
		return;
	}

	m_stopRequested = true;
	// Each process owns one registration. The broker it may have spawned
	// serves other feeds too and exits after its last registration goes away.
	process_stop::request(m_process);
}

std::string GoIRL_Process::getStreamUrl(const std::string &publicAddress) {
	if (publicAddress.find(':') != std::string::npos &&
	    (publicAddress.empty() || publicAddress.front() != '[')) {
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

	spdlog::error("failed to start go-irl: {}", qUtf8Printable(m_process->errorString()));
	cleanupProcess();
	emit serverError(ServerError::FailedToStart);
}

void GoIRL_Process::readProcessError() {
	if (m_process == nullptr) {
		return;
	}

	m_stderrBuffer.append(m_process->readAllStandardError());
	qsizetype cursor = 0;
	qsizetype newline = 0;

	while ((newline = m_stderrBuffer.indexOf('\n', cursor)) >= 0) {
		const QByteArray line = m_stderrBuffer.mid(cursor, newline - cursor).trimmed();
		cursor = newline + 1;

		if (line.isEmpty()) {
			continue;
		}

		spdlog::warn("go-irl: {}", line.constData());

		if (!m_listening && line.contains("Listening on shared SRTLA UDP")) {
			m_listening = true;
			emit serverStarted();
		} else if (line.contains("SRTLA stream connected to relay from ")) {
			emit publisherChanged(true);
		} else if (line.contains("SRTLA stream disconnected from relay:") ||
			   line.contains("Shared listener disconnected; reconnecting")) {
			emit publisherChanged(false);
		}
	}

	if (cursor > 0) {
		m_stderrBuffer.remove(0, cursor);
	}

	if (m_stderrBuffer.size() > c_maxOutputBufferBytes) {
		m_stderrBuffer.clear();
	}
}

void GoIRL_Process::onProcessFinished(const int exitCode, const QProcess::ExitStatus exitStatus) {
	readProcessError();
	const QByteArray trailing = m_stderrBuffer.trimmed();
	m_stderrBuffer.clear();

	if (!trailing.isEmpty()) {
		spdlog::warn("go-irl: {}", trailing.constData());
	}

	const bool requested = m_stopRequested;
	const bool listening = m_listening;

	m_listening = false;

	spdlog::log(requested ? spdlog::level::info : spdlog::level::err, "go-irl exited with code {} ({})", exitCode,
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
	process_stop::andWait(m_process);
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
