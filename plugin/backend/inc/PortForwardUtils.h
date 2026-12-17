#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <string>

#include <QFuture>
#include <QFutureWatcher>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>

#include <miniupnpc/miniupnpc.h>

class PortForwarder final : public QObject {
	Q_OBJECT

public:
	enum class Protocol : bool { TCP, UDP };

	PortForwarder() = delete;
	PortForwarder(const PortForwarder &) = delete;
	PortForwarder &operator=(const PortForwarder &) = delete;

	explicit PortForwarder(uint16_t portNumber, Protocol protocol);
	~PortForwarder() override;

	void forward();
	void close();
	bool isForwarded() const;
	uint16_t port() const;
	Protocol protocol() const;
	std::optional<std::string> publicAddress() const;

	static uint16_t getAvailablePort();
	static bool isForwardingPossible();
	static bool isLocalNetworkBlocked();
	static void waitForInitialAvailabilityCheck();
	static uint16_t reserveUdpPort(uint16_t preferred = 0);
	static void releaseUdpPort(uint16_t port);

signals:
	void onPortForwardFinished(bool success);
	void availabilityChanged(bool available);

private:
	struct GatewayInfo {
		std::string controlUrl;
		std::string serviceType;
		std::string lanAddress;
	};

	bool tryForwardPortUPnP();
	bool tryForwardWithGateway(const GatewayInfo &gateway);
	bool tryClosePortUPnP() const;
	bool tryRenewPortLeaseUPnP() const;
	static std::optional<uint32_t> queryLeaseDuration(const GatewayInfo &gateway, const std::string &port,
							  const std::string &protocol);
	static std::chrono::seconds computeRenewInterval(uint32_t leaseSeconds);
	static const std::string &mappingDescription();
	void startNetworkMonitoring();
	void checkNetworkInterfaces();
	void checkForwardingAvailability();
	void scheduleUnavailableRetry();
	void startAvailabilityCheckLocked();
	static QStringList networkInterfaces();
	static bool discoverGateway(GatewayInfo &gateway, int *discoveryError = nullptr);
	static std::optional<GatewayInfo> cachedGateway();
	static void cacheGateway(const GatewayInfo &gateway, uint64_t generation);
	static void invalidateCachedGateway();

	static constexpr std::chrono::seconds FALLBACK_LEASE_DURATION_LONG = std::chrono::seconds(86400);
	static constexpr std::chrono::seconds FALLBACK_LEASE_DURATION_SHORT = std::chrono::seconds(3600);
	static constexpr std::chrono::seconds MIN_RENEW_INTERVAL = std::chrono::seconds(30);
	static constexpr std::chrono::seconds MAX_RENEW_INTERVAL = std::chrono::seconds(43200);
	static constexpr std::chrono::seconds RETRY_MIN_INTERVAL = std::chrono::seconds(2);
	static constexpr std::chrono::seconds RETRY_MAX_INTERVAL = std::chrono::seconds(30);
	static constexpr std::chrono::seconds NETWORK_POLL_INTERVAL = std::chrono::seconds(10);
	static constexpr uint16_t DEFAULT_PORT = 5000;
	static constexpr int MAX_UDP_PORT_BIND_ATTEMPTS = 32;
	static constexpr size_t UPNP_IP_BUFFER_SIZE = 40;
	static constexpr size_t UPNP_PORT_BUFFER_SIZE = 16;
	static constexpr size_t UPNP_DESC_BUFFER_SIZE = 80;
	static constexpr size_t UPNP_ENABLED_BUFFER_SIZE = 16;
	static constexpr size_t UPNP_LEASE_BUFFER_SIZE = 32;
	static constexpr size_t UPNP_LAN_ADDRESS_BUFFER_SIZE = 64;
	static constexpr int DECIMAL_BASE = 10;
	static constexpr uint64_t LEASE_RENEW_RATIO_NUM = 3;
	static constexpr uint64_t LEASE_RENEW_RATIO_DEN = 4;
	static constexpr int UPNP_DISCOVERY_DELAY_MS = 2000;
	static constexpr unsigned char UPNP_DISCOVERY_TTL = 2;
	static constexpr int UPNP_VALID_IGD_STATUS = 1;

	static std::mutex s_reservedPortsMutex;
	static std::set<uint16_t> s_reservedPorts;
	static bool udpPortFree(uint16_t port);
	static std::mutex s_availabilityMutex;
	static std::mutex s_discoveryMutex;
	static std::condition_variable s_availabilityCondition;
	static std::atomic<bool> s_forwardingAvailable;
	static std::atomic<bool> s_localNetworkBlocked;
	static bool s_initialAvailabilityChecked;
	static bool s_availabilityCheckInFlight;
	static size_t s_instanceCount;
	static uint64_t s_networkGeneration;
	static std::optional<GatewayInfo> s_cachedGateway;

	uint16_t m_portNumber{0};
	std::string m_port;
	std::string m_protocol;
	std::atomic<bool> m_forwarded{false};
	std::atomic<bool> m_forwardInProgress{false};
	std::atomic<uint64_t> m_forwardGeneration{0};
	QStringList m_networkInterfaces;

	QThreadPool m_upnpPool;
	QFuture<void> m_leaseRenewFuture;
	QList<QFutureWatcher<void> *> m_availabilityWatchers;
	QTimer *m_timer;
	QTimer *m_networkTimer;
	QTimer *m_availabilityRetryTimer;
	std::chrono::seconds m_availabilityRetryDelay{RETRY_MIN_INTERVAL};

	mutable std::mutex m_stateMutex;
	GatewayInfo m_gateway;
	std::string m_publicAddress;
	uint32_t m_leaseDurationSec{0};
	std::chrono::seconds m_leaseRenewInterval{0};
};
