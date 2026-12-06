#pragma once

#include <ConnectionHandler.h>
#include <QByteArray>
#include <QUrl>

class QTimer;

class RelayConnectionHandler final : public ConnectionHandler {
public:
	using ConnectionHandler::ConnectionHandler;
	~RelayConnectionHandler() override;
	void start(const std::string &streamId, StreamProtocol protocol) override;
	void stop() override;
	uint16_t localSrtPort() const override;
	std::optional<SrtReadSource> remoteSrtSource() const override;

private:
	void sendStartRequest();
	void pollAvailability();
	void setAvailable(bool available);
	QUrl m_feedUrl;
	QByteArray m_apiKey;
	QByteArray m_requestBody;
	std::string m_streamId;
	std::optional<SrtReadSource> m_readSource;
	QTimer *m_pollTimer{nullptr};
	int m_startAttempts{0};
	uint64_t m_generation{0};
	bool m_running{false};
	bool m_startPending{false};
	bool m_feedCreated{false};
	bool m_pollPending{false};
	bool m_available{false};
};
