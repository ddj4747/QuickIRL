#pragma once

#include <ConnectionHandler.h>
#include <QByteArray>
#include <QUrl>

class RelayConnectionHandler final : public ConnectionHandler {
public:
	using ConnectionHandler::ConnectionHandler;
	~RelayConnectionHandler() override;
	void start(const std::string &streamId, StreamProtocol protocol) override;
	void stop() override;
	uint16_t localSrtPort() const override;

private:
	void sendStartRequest();
	QUrl m_feedUrl;
	QByteArray m_apiKey;
	QByteArray m_requestBody;
	std::string m_streamId;
	int m_startAttempts{0};
	uint64_t m_generation{0};
	bool m_running{false};
	bool m_startPending{false};
	bool m_feedCreated{false};
};
