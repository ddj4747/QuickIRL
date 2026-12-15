#pragma once

#include <StreamHandler.h>
#include <QPointer>
#include <QString>

class MediamtxStreamHandler final : public StreamHandler {
	Q_OBJECT

public:
	explicit MediamtxStreamHandler(QObject *parent = nullptr);

	void start(const std::string &streamId, StreamProtocol protocol, const std::string &publicAddress,
		   uint16_t port) override;
	void stop(const std::string &streamId) override;

	static void prepareForShutdown();

private:
	static MediamtxManager *sharedManager();
	static MediamtxManager *s_manager;
	static bool s_shutdownPrepared;

	QPointer<MediamtxManager> m_manager;
	std::string m_streamId;
	QString m_streamIdQ;
	StreamProtocol m_protocol{};
};
