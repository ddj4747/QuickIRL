#pragma once

#include <RelayConfig.h>
#include <QByteArray>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkRequest>
#include <cstdint>
#include <deque>
#include <map>
#include <string>

#ifndef NO_DISCARD
#define NO_DISCARD [[nodiscard]]
#endif

enum class StreamProtocol : uint8_t { MoQ, SRT, WebRTC, RTSP, RTMP, HLS, MPEGTS, RTP, SRTLA };

class MediamtxManager final : public QObject {
	Q_OBJECT

public:
	enum class ServerError { FailedToStart, IncorrectInput, Crashed };

	explicit MediamtxManager(const QString &executablePath, const QString &configPath, const RelayConfig &config);
	MediamtxManager(const MediamtxManager &) = delete;
	MediamtxManager &operator=(const MediamtxManager &) = delete;
	MediamtxManager(MediamtxManager &&) = delete;
	MediamtxManager &operator=(MediamtxManager &&) = delete;
	~MediamtxManager() override;

	void startServer();
	void stopServer();
	NO_DISCARD bool running() const;
	NO_DISCARD bool ready() const;
	QString publishLink(const std::string &streamId, StreamProtocol protocol, const std::string &host) const;
	static QString readStreamId(const std::string &streamId, StreamProtocol protocol);
	void addInput(const std::string &streamId, StreamProtocol protocol, const std::string &ip);
	void removeInput(const std::string &streamId, StreamProtocol protocol);

signals:
	void serverStarted();
	void serverStopped();
	void serverError(ServerError error);
	void inputAdded(const QString &name, const QString &publishUrl);
	void inputAvailable(const QString &name);
	void inputUnavailable(const QString &name);
	void inputRemoved(const QString &name);
	void inputError(const QString &name, const QString &error);

private:
	struct PendingInput {
		std::string streamId;
		StreamProtocol protocol;
		std::string ip;
	};

	void onProcessStarted();
	void onProcessErrorOccurred(QProcess::ProcessError error);
	void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
	void readProcessOutput();
	void handleOutputLine(const QByteArray &line);
	void setInputAvailability(const std::string &streamId, bool available);
	void addInputWhenReady(const std::string &streamId, StreamProtocol protocol, const std::string &ip);
	void flushPendingInputs();
	void terminateProcess();
	void cleanupProcess();
	static QString pathName(const std::string &streamId, StreamProtocol protocol);
	void pollInputAvailability();

	QString m_executablePath;
	QString m_configPath;
	const RelayConfig m_config;
	QProcess *m_process{nullptr};
	QByteArray m_stdoutBuffer;
	QNetworkAccessManager *m_networkAccessManager{nullptr};
	std::deque<PendingInput> m_pendingInputs;
	std::map<std::string, std::pair<StreamProtocol, bool>> m_inputs;
	QTimer *m_inputStatusTimer{nullptr};
	uint64_t m_statusPollGeneration{0};
	bool m_statusPollPending{false};
	bool m_statusPollDirty{false};
	bool m_stopRequested{false};
	bool m_apiReady{false};
};
