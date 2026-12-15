#include <API_Endpoint.h>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QMetaObject>
#include <QSocketNotifier>
#include <QTextStream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

#ifdef _WIN32
BOOL WINAPI consoleCtrlHandler(const DWORD ctrlType) {
	if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT || ctrlType == CTRL_CLOSE_EVENT ||
	    ctrlType == CTRL_SHUTDOWN_EVENT) {
		if (QCoreApplication *const app = QCoreApplication::instance()) {
			QMetaObject::invokeMethod(app, &QCoreApplication::quit, Qt::QueuedConnection);
		}
		return TRUE;
	}
	return FALSE;
}
#else
int s_signalPipe[2] = {-1, -1};

void posixSignalHandler(int) {
	if (s_signalPipe[0] >= 0) {
		const char byte = 1;
		const ssize_t ignored = ::write(s_signalPipe[0], &byte, sizeof(byte));
		(void)ignored;
	}
}
#endif

} // namespace

int main(int argc, char **argv) {
	QCoreApplication app(argc, argv);
	QCoreApplication::setApplicationName(QStringLiteral("obs-relay"));

	QCommandLineParser parser;
	parser.setApplicationDescription(QStringLiteral("OBS Toolkit relay server"));
	parser.addHelpOption();

	const QCommandLineOption generateApiKey(
		QStringLiteral("generate-api-key"),
		QStringLiteral("Generate and save a new API key, then print it to standard output."));

	const QCommandLineOption generateObsKey(
		QStringLiteral("generate-obs-key"),
		QStringLiteral("Generate and save a new OBS connection key, then print it to standard output."));

	parser.addOption(generateApiKey);
	parser.addOption(generateObsKey);
	parser.process(app);

	const QString configDirectory =
		qEnvironmentVariable("RELAY_CONFIG_DIR", QCoreApplication::applicationDirPath());
	const bool regenApiKey = parser.isSet(generateApiKey);
	const bool regenObsKey = parser.isSet(generateObsKey);

	if (regenApiKey && regenObsKey) {
		QTextStream(stderr) << "Choose only one key to regenerate" << Qt::endl;
		return 1;
	}

	QString key;
	QString error;
	bool generated = false;

	if (!API_Endpoint::prepareAccessKey(configDirectory, regenApiKey, key, error, generated)) {
		QTextStream(stderr) << "Failed to prepare relay API key: " << error << Qt::endl;
		return 1;
	}

	if (generated) {
		if (regenApiKey) {
			QTextStream(stdout) << key << Qt::endl;
		} else {
			QTextStream(regenObsKey ? stderr : stdout)
				<< "Relay API key saved to " << QDir(configDirectory).filePath(QStringLiteral("api-key"))
				<< Qt::endl;
		}
	}

	if (regenApiKey) {
		return 0;
	}

	if (!API_Endpoint::prepareAccessKey(configDirectory, regenObsKey, key, error, generated,
					    QStringLiteral("obs-key"))) {
		QTextStream(stderr) << "Failed to prepare OBS connection key: " << error << Qt::endl;
		return 1;
	}

	if (generated) {
		if (regenObsKey) {
			QTextStream(stdout) << key << Qt::endl;
		} else {
			QTextStream(stdout) << "OBS connection key saved to "
					    << QDir(configDirectory).filePath(QStringLiteral("obs-key")) << Qt::endl;
		}
	}

	if (regenObsKey) {
		return 0;
	}

	RelayConfig config;

	if (!RelayConfig::load(configDirectory, config, error)) {
		QTextStream(stderr) << "Failed to load relay configuration: " << error << Qt::endl;
		return 1;
	}

#ifdef _WIN32
	SetConsoleCtrlHandler(consoleCtrlHandler, TRUE);
#else
	std::unique_ptr<QSocketNotifier> signalNotifier;
	if (::socketpair(AF_UNIX, SOCK_STREAM, 0, s_signalPipe) == 0) {
		for (const int fd : s_signalPipe) {
			const int flags = ::fcntl(fd, F_GETFL, 0);
			if (flags >= 0) {
				(void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
			}
			const int fdFlags = ::fcntl(fd, F_GETFD, 0);
			if (fdFlags >= 0) {
				(void)::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);
			}
		}

		struct sigaction sa{};
		sa.sa_handler = posixSignalHandler;
		sigemptyset(&sa.sa_mask);
		sa.sa_flags = SA_RESTART;
		(void)::sigaction(SIGINT, &sa, nullptr);
		(void)::sigaction(SIGTERM, &sa, nullptr);

		signalNotifier = std::make_unique<QSocketNotifier>(s_signalPipe[1], QSocketNotifier::Read, &app);
		QObject::connect(signalNotifier.get(), &QSocketNotifier::activated, &app, [&signalNotifier]() {
			signalNotifier->setEnabled(false);
			char drain[32];
			while (::read(s_signalPipe[1], drain, sizeof(drain)) > 0) {
			}
			QCoreApplication::quit();
		});
	}
#endif

	API_Endpoint &api = API_Endpoint::getInstance();
#ifdef _WIN32
	const std::filesystem::path apiDirectory(configDirectory.toStdWString());
#else
	const std::filesystem::path apiDirectory(configDirectory.toStdString());
#endif

	if (!api.start(apiDirectory, config)) {
		QTextStream(stderr) << "Failed to start relay API server" << Qt::endl;
		return 1;
	}

	const int result = QCoreApplication::exec();
	api.stop();

#ifndef _WIN32
	signalNotifier.reset();
	for (int &fd : s_signalPipe) {
		if (fd >= 0) {
			::close(fd);
			fd = -1;
		}
	}
#endif

	return result;
}
