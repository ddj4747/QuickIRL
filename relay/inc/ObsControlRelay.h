#pragma once

#define CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib/httplib.h>

#include <QByteArray>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class ObsControlRelay final {
public:
	using Authorize = std::function<bool(const httplib::Request &, httplib::Response &, bool)>;

	ObsControlRelay() = default;
	ObsControlRelay(const ObsControlRelay &) = delete;
	ObsControlRelay &operator=(const ObsControlRelay &) = delete;
	~ObsControlRelay();

	bool start(const std::filesystem::path &certificate, const std::filesystem::path &key, uint16_t port,
		   Authorize authorize);
	void stop();

private:
	static constexpr unsigned char c_asciiMinPrintable = 0x20;
	static constexpr unsigned char c_asciiDel = 0x7f;
	static constexpr size_t c_httpBaseThreads = 8;
	static constexpr size_t c_httpMaxThreads = 64;
	static constexpr int c_httpTimeoutSec = 5;
	static constexpr size_t c_maxPayloadBytes = 64 * 1024;
	static constexpr size_t c_maxWsMessageBytes = 128 * 1024;
	static constexpr size_t c_maxContentTypeLength = 256;
	static constexpr size_t c_maxPendingRequests = 32;
	static constexpr int c_wsPingIntervalSec = 10;
	static constexpr int c_wsMaxMissedPongs = 2;
	static constexpr int c_wsReadTimeoutSec = 1;
	static constexpr int c_minHttpStatus = 200;
	static constexpr int c_maxHttpStatus = 599;
	static constexpr std::chrono::seconds c_forwardTimeout{15};

	struct PendingRequest {
		std::condition_variable changed;
		bool completed{false};
		int status{httplib::StatusCode::ServiceUnavailable_503};
		std::string body;
		std::string contentType;
	};

	static bool hasControlChar(const QByteArray &value);
	void handleConnection(httplib::ws::WebSocket &socket);
	void handleResponse(const std::string &message);
	void forward(const httplib::Request &request, httplib::Response &response);
	std::vector<std::shared_ptr<PendingRequest>> disconnectLocked() const;
	static void notifyAll(const std::vector<std::shared_ptr<PendingRequest>> &requests);

	std::unique_ptr<httplib::SSLServer> m_server;
	std::thread m_thread;
	Authorize m_authorize;
	std::mutex m_mutex;
	std::condition_variable m_writersDrained;
	httplib::ws::WebSocket *m_socket{nullptr};
	size_t m_activeWriters{0};
	std::map<std::string, std::shared_ptr<PendingRequest>> m_pending;
	bool m_stopping{false};
};
