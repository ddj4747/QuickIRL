#include <PortForwardUtils.h>

#include <QtConcurrent/QtConcurrent>
#include <QFutureWatcher>
#include <QNetworkInformation>
#include <QNetworkInterface>
#include <QUdpSocket>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <mutex>
#include <plugin-support.h>
#include <set>

#include <miniupnpc/miniupnpc.h>
#include <miniupnpc/upnpcommands.h>

std::mutex PortForwarder::s_availabilityMutex;
std::condition_variable PortForwarder::s_availabilityCondition;
std::atomic<bool> PortForwarder::s_forwardingAvailable{false};
std::atomic<bool> PortForwarder::s_localNetworkBlocked{false};
bool PortForwarder::s_initialAvailabilityChecked = false;
size_t PortForwarder::s_instanceCount = 0;
uint64_t PortForwarder::s_networkGeneration = 0;
std::optional<PortForwarder::GatewayInfo> PortForwarder::s_cachedGateway;

PortForwarder::PortForwarder(const uint16_t portNumber, const Protocol protocol)
	: m_port(std::to_string(portNumber)),
	  m_protocol(protocol == Protocol::TCP ? "TCP" : "UDP"),
	  m_timer(new QTimer(this)),
	  m_networkTimer(new QTimer(this)),
	  m_availabilityRetryTimer(new QTimer(this)) {
	connect(m_timer, &QTimer::timeout, this, [this]() {
		if (!m_leaseRenewFuture.isFinished()) {
			return;
		}

		m_leaseRenewFuture = QtConcurrent::run([this]() { (void)tryRenewPortLeaseUPnP(); });
	});

	m_availabilityRetryTimer->setSingleShot(true);
	connect(m_availabilityRetryTimer, &QTimer::timeout, this, [this]() {
		if (!isForwardingPossible()) {
			checkForwardingAvailability();
		}
	});

	{
		std::lock_guard<std::mutex> lock(s_availabilityMutex);
		if (s_instanceCount++ == 0) {
			s_forwardingAvailable.store(false);
			s_localNetworkBlocked.store(false);
			s_initialAvailabilityChecked = false;
			startAvailabilityCheckLocked();
		}
	}

	startNetworkMonitoring();
}

PortForwarder::~PortForwarder() {
	m_timer->stop();
	m_networkTimer->stop();
	m_availabilityRetryTimer->stop();
	m_forwardFuture.waitForFinished();
	m_leaseRenewFuture.waitForFinished();
	for (QFutureWatcher<void> *watcher : m_availabilityWatchers) {
		watcher->waitForFinished();
	}

	{
		std::lock_guard<std::mutex> lock(s_availabilityMutex);
		--s_instanceCount;
	}
	s_availabilityCondition.notify_all();

	if (!m_forwarded.load()) {
		return;
	}

	(void)tryClosePortUPnP();
}

void PortForwarder::forward() {
	if (m_forwarded.load() || m_forwardInProgress.exchange(true)) {
		return;
	}

	m_forwardFuture = QtConcurrent::run([this]() {
		waitForInitialAvailabilityCheck();
		// Always attempt discovery/forwarding even if the initial check failed (for example,
		// after the user grants macOS Local Network permission and clicks Retry Connection).
		if (!tryForwardPortUPnP()) {
			QMetaObject::invokeMethod(
				this,
				[this]() {
					m_forwardInProgress.store(false);
					emit onPortForwardFinished(false);
				},
				Qt::QueuedConnection);
			return;
		}

		s_forwardingAvailable.store(true);
		s_localNetworkBlocked.store(false);
		m_forwarded.store(true);
		QMetaObject::invokeMethod(
			this,
			[this]() {
				m_forwardInProgress.store(false);
				m_availabilityRetryTimer->stop();
				m_availabilityRetryDelay = RETRY_MIN_INTERVAL;
				if (m_leaseRenewInterval.count() > 0) {
					m_timer->setInterval(m_leaseRenewInterval);
					m_timer->start();
				} else {
					m_timer->stop();
				}

				emit availabilityChanged(true);
				emit onPortForwardFinished(true);
			},
			Qt::QueuedConnection);
	});
}

void PortForwarder::close() {
	m_timer->stop();
	(void)tryClosePortUPnP();
	m_publicAddress.clear();
	m_forwarded.store(false);
}

bool PortForwarder::isForwarded() const {
	return m_forwarded.load();
}

uint16_t PortForwarder::port() const {
	return std::stoi(m_port);
}

PortForwarder::Protocol PortForwarder::protocol() const {
	return m_protocol == "TCP" ? Protocol::TCP : Protocol::UDP;
}

std::optional<std::string> PortForwarder::publicAddress() const {
	return m_publicAddress.empty() ? std::nullopt : std::optional<std::string>(m_publicAddress);
}

uint16_t PortForwarder::getAvailablePort() {
	return 5000; // TODO implement this function
}

bool PortForwarder::isForwardingPossible() {
	return s_forwardingAvailable.load();
}

bool PortForwarder::isLocalNetworkBlocked() {
	return s_localNetworkBlocked.load();
}

void PortForwarder::waitForInitialAvailabilityCheck() {
	std::unique_lock<std::mutex> lock(s_availabilityMutex);
	s_availabilityCondition.wait(lock, []() { return s_initialAvailabilityChecked || s_instanceCount == 0; });
}

void PortForwarder::startNetworkMonitoring() {
	m_networkInterfaces = networkInterfaces();
	connect(m_networkTimer, &QTimer::timeout, this, &PortForwarder::checkNetworkInterfaces);
	m_networkTimer->start(std::chrono::seconds(5));

	if (QNetworkInformation::loadDefaultBackend()) {
		QNetworkInformation *networkInformation = QNetworkInformation::instance();
		connect(networkInformation, &QNetworkInformation::reachabilityChanged, this,
			[this]() { checkForwardingAvailability(); });
		connect(networkInformation, &QNetworkInformation::transportMediumChanged, this,
			[this]() { checkForwardingAvailability(); });
	}
}

QStringList PortForwarder::networkInterfaces() {
	QStringList interfaces;
	for (const QNetworkInterface &interface : QNetworkInterface::allInterfaces()) {
		if (!(interface.flags() & QNetworkInterface::IsUp) ||
		    !(interface.flags() & QNetworkInterface::IsRunning) ||
		    (interface.flags() & QNetworkInterface::IsLoopBack)) {
			continue;
		}

		for (const QNetworkAddressEntry &address : interface.addressEntries()) {
			interfaces.append(interface.name() + QLatin1Char('/') + address.ip().toString());
		}
	}

	interfaces.sort();
	return interfaces;
}

void PortForwarder::checkNetworkInterfaces() {
	const QStringList interfaces = networkInterfaces();
	if (interfaces == m_networkInterfaces) {
		return;
	}

	m_networkInterfaces = interfaces;
	m_availabilityRetryDelay = RETRY_MIN_INTERVAL;
	checkForwardingAvailability();
}

void PortForwarder::checkForwardingAvailability() {
	std::lock_guard<std::mutex> lock(s_availabilityMutex);
	startAvailabilityCheckLocked();
}

void PortForwarder::scheduleUnavailableRetry() {
	if (isForwardingPossible() || m_availabilityRetryTimer->isActive()) {
		return;
	}

	m_availabilityRetryTimer->start(m_availabilityRetryDelay);
	m_availabilityRetryDelay = std::min(m_availabilityRetryDelay * 2, RETRY_MAX_INTERVAL);
}

void PortForwarder::startAvailabilityCheckLocked() {
	const uint64_t generation = ++s_networkGeneration;
	QFutureWatcher<void> *watcher = new QFutureWatcher<void>(this);
	m_availabilityWatchers.append(watcher);
	connect(watcher, &QFutureWatcher<void>::finished, this, [this, watcher]() {
		m_availabilityWatchers.removeOne(watcher);
		watcher->deleteLater();

		const bool available = isForwardingPossible();
		if (available) {
			m_availabilityRetryTimer->stop();
			m_availabilityRetryDelay = RETRY_MIN_INTERVAL;
		} else {
			scheduleUnavailableRetry();
		}

		emit availabilityChanged(available);
	});
	watcher->setFuture(QtConcurrent::run([generation]() {
		GatewayInfo gateway;
		int discoveryError = UPNPDISCOVER_SUCCESS;
		const bool available = discoverGateway(gateway, &discoveryError);

		{
			std::lock_guard<std::mutex> lock(s_availabilityMutex);
			if (generation == s_networkGeneration) {
				s_forwardingAvailable.store(available);
#ifdef __APPLE__
				s_localNetworkBlocked.store(!available && discoveryError == UPNPDISCOVER_SOCKET_ERROR);
#else
				s_localNetworkBlocked.store(false);
#endif
				if (available) {
					s_cachedGateway = gateway;
				} else {
					s_cachedGateway.reset();
				}
			}
			s_initialAvailabilityChecked = true;
		}
		s_availabilityCondition.notify_all();
	}));
}

std::mutex PortForwarder::s_reservedPortsMutex;
std::set<uint16_t> PortForwarder::s_reservedPorts;

bool PortForwarder::udpPortFree(const uint16_t port) {
	QUdpSocket socket;
	return socket.bind(QHostAddress::AnyIPv4, port, QAbstractSocket::DontShareAddress);
}

uint16_t PortForwarder::reserveUdpPort(const uint16_t preferred) {
	std::lock_guard<std::mutex> lock(s_reservedPortsMutex);

	if (preferred != 0 && !s_reservedPorts.contains(preferred) && udpPortFree(preferred)) {
		s_reservedPorts.insert(preferred);
		return preferred;
	}

	for (int attempt = 0; attempt < 32; ++attempt) {
		QUdpSocket socket;
		if (!socket.bind(QHostAddress::AnyIPv4, 0, QAbstractSocket::DontShareAddress)) {
			return 0;
		}

		const auto port = static_cast<uint16_t>(socket.localPort());
		socket.close();
		if (port == 0 || s_reservedPorts.contains(port)) {
			continue;
		}

		s_reservedPorts.insert(port);
		return port;
	}

	return 0;
}

void PortForwarder::releaseUdpPort(const uint16_t port) {
	if (port == 0) {
		return;
	}

	std::lock_guard<std::mutex> lock(s_reservedPortsMutex);
	s_reservedPorts.erase(port);
}

std::optional<PortForwarder::GatewayInfo> PortForwarder::cachedGateway() {
	std::lock_guard<std::mutex> lock(s_availabilityMutex);
	return s_cachedGateway;
}

void PortForwarder::cacheGateway(const GatewayInfo &gateway, const uint64_t generation) {
	std::lock_guard<std::mutex> lock(s_availabilityMutex);
	if (generation == s_networkGeneration) {
		s_cachedGateway = gateway;
	}
}

void PortForwarder::invalidateCachedGateway() {
	std::lock_guard<std::mutex> lock(s_availabilityMutex);
	s_cachedGateway.reset();
}

const std::string &PortForwarder::mappingDescription() {
	static const std::string name = std::format("OBS_PLUGIN_{}_{}", PLUGIN_NAME, PLUGIN_VERSION);
	return name;
}

std::optional<uint32_t> PortForwarder::queryLeaseDuration(const GatewayInfo &gateway, const std::string &port,
							  const std::string &protocol) {
	char intClient[40] = {};
	char intPort[16] = {};
	char desc[80] = {};
	char enabled[16] = {};
	char leaseDuration[32] = {};

	const int ret = UPNP_GetSpecificPortMappingEntry(gateway.controlUrl.c_str(), gateway.serviceType.c_str(),
							 port.c_str(), protocol.c_str(), nullptr, intClient, intPort,
							 desc, enabled, leaseDuration);
	if (ret != UPNPCOMMAND_SUCCESS || leaseDuration[0] == '\0') {
		return std::nullopt;
	}

	char *endPtr = nullptr;
	const unsigned long parsed = std::strtoul(leaseDuration, &endPtr, 10);
	if (endPtr == leaseDuration || (endPtr != nullptr && *endPtr != '\0')) {
		return std::nullopt;
	}

	return static_cast<uint32_t>(std::min<unsigned long>(parsed, std::numeric_limits<uint32_t>::max()));
}

std::chrono::seconds PortForwarder::computeRenewInterval(const uint32_t leaseSeconds) {
	if (leaseSeconds == 0) {
		return std::chrono::seconds(0);
	}

	const uint64_t threeQuarters = (static_cast<uint64_t>(leaseSeconds) * 3ULL) / 4ULL;
	const uint64_t target = threeQuarters > 0 ? threeQuarters : std::max<uint64_t>(leaseSeconds / 2ULL, 1ULL);
	const uint64_t clamped = std::clamp<uint64_t>(target, static_cast<uint64_t>(MIN_RENEW_INTERVAL.count()),
						      static_cast<uint64_t>(MAX_RENEW_INTERVAL.count()));
	return std::chrono::seconds(std::min<uint64_t>(clamped, std::max<uint64_t>(leaseSeconds - 1ULL, 1ULL)));
}

bool PortForwarder::tryForwardWithGateway(const GatewayInfo &gateway) {
	const std::string &name = mappingDescription();
	const uint32_t candidateLeases[] = {
		0U,
		static_cast<uint32_t>(FALLBACK_LEASE_DURATION_LONG.count()),
		static_cast<uint32_t>(FALLBACK_LEASE_DURATION_SHORT.count()),
	};

	uint32_t requestedLease = 0;
	int result = UPNPCOMMAND_UNKNOWN_ERROR;
	for (const uint32_t candidate : candidateLeases) {
		const std::string leaseStr = std::to_string(candidate);
		result = UPNP_AddPortMapping(gateway.controlUrl.c_str(), gateway.serviceType.c_str(), m_port.c_str(),
					     m_port.c_str(), gateway.lanAddress.c_str(), name.c_str(),
					     m_protocol.c_str(), nullptr, leaseStr.c_str());
		if (result == UPNPCOMMAND_SUCCESS) {
			requestedLease = candidate;
			break;
		}
	}

	if (result != UPNPCOMMAND_SUCCESS) {
		obs_log(LOG_WARNING, "UPnP AddPortMapping failed for %s port %s (error %d)", m_protocol.c_str(),
			m_port.c_str(), result);
		return false;
	}

	m_gateway = gateway;
	const std::optional<uint32_t> actualLease = queryLeaseDuration(gateway, m_port, m_protocol);
	const uint32_t effectiveLease = actualLease.value_or(requestedLease);
	m_leaseDurationSec = requestedLease;
	m_leaseRenewInterval = computeRenewInterval(effectiveLease);

	if (m_leaseRenewInterval.count() == 0) {
		obs_log(LOG_INFO, "UPnP forwarded %s port %s (permanent lease; no periodic renewal)",
			m_protocol.c_str(), m_port.c_str());
	} else {
		obs_log(LOG_INFO, "UPnP forwarded %s port %s (lease %us; renewing every %llds)", m_protocol.c_str(),
			m_port.c_str(), effectiveLease, static_cast<long long>(m_leaseRenewInterval.count()));
	}

	char externalIPAddress[40] = {0};
	if (UPNP_GetExternalIPAddress(m_gateway.controlUrl.c_str(), m_gateway.serviceType.c_str(), externalIPAddress) ==
	    UPNPCOMMAND_SUCCESS) {
		m_publicAddress = externalIPAddress;
	}

	return true;
}

bool PortForwarder::tryForwardPortUPnP() {
	if (const std::optional<GatewayInfo> cached = cachedGateway(); cached.has_value()) {
		if (tryForwardWithGateway(*cached)) {
			return true;
		}

		invalidateCachedGateway();
	}

	uint64_t generation = 0;
	{
		std::lock_guard<std::mutex> lock(s_availabilityMutex);
		generation = s_networkGeneration;
	}

	GatewayInfo discovered;
	int discoveryError = UPNPDISCOVER_SUCCESS;
	if (!discoverGateway(discovered, &discoveryError)) {
#ifdef __APPLE__
		if (discoveryError == UPNPDISCOVER_SOCKET_ERROR) {
			s_localNetworkBlocked.store(true);
		}
#endif
		return false;
	}

	if (!tryForwardWithGateway(discovered)) {
		return false;
	}

	cacheGateway(discovered, generation);
	return true;
}

bool PortForwarder::discoverGateway(GatewayInfo &gateway, int *discoveryError) {
	int error = UPNPDISCOVER_SUCCESS;

	UPNPDev *devlist = upnpDiscover(2000, nullptr, nullptr, 0, 0, 2, &error);
	if (discoveryError) {
		*discoveryError = error;
	}

	if (!devlist) {
#ifdef __APPLE__
		if (error == UPNPDISCOVER_SOCKET_ERROR) {
			obs_log(LOG_INFO,
				"UPnP discovery blocked (error %i); if macOS Local Network permission was just granted, discovery will retry automatically.",
				error);
		} else {
			obs_log(LOG_INFO, "No UPnP device found or discovery error: %i", error);
		}
#else
		obs_log(LOG_INFO, "No UPnP device found or discovery error: %i", error);
#endif
		return false;
	}

	UPNPUrls urls{};
	IGDdatas data{};
	char address[64] = {0};
	const int status = UPNP_GetValidIGD(devlist, &urls, &data, address, sizeof(address));
	freeUPNPDevlist(devlist);
	if (status != 1) {
		obs_log(LOG_INFO, "No valid Internet Gateway Device found.");
		if (status != 0) {
			FreeUPNPUrls(&urls);
		}
		return false;
	}

	gateway.controlUrl = urls.controlURL ? urls.controlURL : "";
	gateway.serviceType = data.first.servicetype;
	gateway.lanAddress = address;
	FreeUPNPUrls(&urls);
	return !gateway.controlUrl.empty();
}

bool PortForwarder::tryClosePortUPnP() const {
	if (!m_forwarded.load() || m_gateway.controlUrl.empty()) {
		return true;
	}

	const int result = UPNP_DeletePortMapping(m_gateway.controlUrl.c_str(), m_gateway.serviceType.c_str(),
						  m_port.c_str(), m_protocol.c_str(), nullptr);

	return (result == UPNPCOMMAND_SUCCESS);
}

bool PortForwarder::tryRenewPortLeaseUPnP() const {
	if (m_gateway.controlUrl.empty()) {
		return false;
	}

	const std::string &name = mappingDescription();
	const std::string leaseDuration = std::to_string(m_leaseDurationSec);

	const int result = UPNP_AddPortMapping(m_gateway.controlUrl.c_str(), m_gateway.serviceType.c_str(),
					       m_port.c_str(), m_port.c_str(), m_gateway.lanAddress.c_str(),
					       name.c_str(), m_protocol.c_str(), nullptr, leaseDuration.c_str());
	if (result != UPNPCOMMAND_SUCCESS) {
		obs_log(LOG_WARNING, "UPnP lease renewal failed for %s port %s (error %d)", m_protocol.c_str(),
			m_port.c_str(), result);
	}

	return (result == UPNPCOMMAND_SUCCESS);
}
