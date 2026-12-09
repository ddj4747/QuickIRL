#pragma once

#include <ConnectionHandler.h>
#include <QByteArray>
#include <QUrl>
#include <memory>

class RelayConnectionHandler final : public ConnectionHandler {
public:
	explicit RelayConnectionHandler(QObject *parent = nullptr);
	~RelayConnectionHandler() override;
	void start(const std::string &streamId, StreamProtocol protocol) override;
	void stop() override;
	uint16_t localSrtPort() const override;
	std::optional<SrtReadSource> remoteSrtSource() const override;

private:
	struct AvailabilityWatcher;

	void sendStartRequest();
	void startAvailabilityWatcher();
	void stopAvailabilityWatcher();
	void setAvailable(bool available);

	QUrl m_feedUrl;
	QByteArray m_apiKey;
	QByteArray m_requestBody;
	std::string m_streamId;
	std::optional<SrtReadSource> m_readSource;
	std::unique_ptr<AvailabilityWatcher> m_availabilityWatcher;
	int m_startAttempts{0};
	uint64_t m_generation{0};
	bool m_running{false};
	bool m_startPending{false};
	bool m_feedCreated{false};
	bool m_available{false};
};
