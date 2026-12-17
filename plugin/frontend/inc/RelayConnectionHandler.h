#pragma once

#include <ConnectionHandler.h>
#include <QByteArray>
#include <QUrl>
#include <chrono>
#include <functional>
#include <memory>

namespace httplib {
class Client;
}

class RelayConnectionHandler final : public ConnectionHandler {
public:
	explicit RelayConnectionHandler(QObject *parent = nullptr);
	~RelayConnectionHandler() override;
	void start(const std::string &streamId, StreamProtocol protocol) override;
	void stop() override;
	uint16_t localSrtPort() const override;
	std::optional<SrtReadSource> remoteSrtSource() const override;

private:
	enum class RelayMethod { Get, Post, Delete };

	struct RelayResponse {
		int status{0};
		std::string body;
		std::string error;
	};

	struct AvailabilityWatcher;

	static constexpr int c_longPollWaitMs = 25000;
	static constexpr std::chrono::seconds c_requestTimeout{10};
	static constexpr std::chrono::seconds c_longPollReadTimeout{30};
	static constexpr std::chrono::milliseconds c_fallbackPollInterval{250};
	static constexpr std::chrono::milliseconds c_errorBackoffMin{250};
	static constexpr std::chrono::milliseconds c_errorBackoffMax{10000};
	static constexpr std::chrono::milliseconds c_fastResponseThreshold{200};
	static constexpr std::chrono::milliseconds c_startRetryDelay{500};
	static constexpr int c_maxStartAttempts = 20;
	static constexpr int c_maxConsecutivePollErrors = 3;
	static constexpr int c_maxPort = 65535;

	static std::string relayOrigin(const QUrl &url);
	static void configureRelayClient(httplib::Client &client, std::chrono::seconds readTimeout);
	static RelayResponse sendRelayRequest(const QUrl &url, const QByteArray &apiKey, RelayMethod method,
					      const QByteArray &body);
	static void runRelayRequest(const QUrl &url, const QByteArray &apiKey, RelayMethod method,
				    const QByteArray &body, std::function<void(const RelayResponse &)> done = {});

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
