#pragma once

#define CPPHTTPLIB_OPENSSL_SUPPORT

#include <functional>
#include <atomic>
#include <mutex>
#include <thread>
#include <httplib/httplib.h>
#include <PortForwardUtils.h>

class API_Endpoint final {
public:
	~API_Endpoint() = default;

	static API_Endpoint &getInstance();
	bool start();
	void stop();

	void setAccessKey(const std::string &accessKey);
	void setEnabled(bool enabled);
	uint16_t getPort();
	QString getIp() const;

private:
	static constexpr const char *API_SERVER_HOST = "0.0.0.0";
	static constexpr uint16_t API_SERVER_PORT = 5643;
	static constexpr size_t API_MAX_PAYLOAD_BYTES = 64 * 1024;
	static constexpr int API_TIMEOUT_SECONDS = 5;
	static constexpr unsigned long SHUTDOWN_POLL_INTERVAL_MS = 1;

	static bool constantTimeEquals(const std::string &a, const std::string &b);
	static bool runOnUiThread(const std::function<void()> &function);
	static bool postToUiThread(std::function<void()> function);

	void registerEndpoints() const;
	bool authorize(const httplib::Request &req, httplib::Response &res) const;
	void updatePortForwarderState(bool enabled);

	std::thread m_httpThread;
	std::atomic<bool> m_stopping{false};
	std::atomic<bool> m_httpExited{true};
	std::unique_ptr<httplib::SSLServer> m_server;
	mutable std::mutex m_authMutex;
	std::string m_accessKey{};
	std::unique_ptr<PortForwarder> m_portForwarder;
	bool m_enabled{true};
};
