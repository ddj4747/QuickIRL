#pragma once

#define CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib/httplib.h>

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <QPointer>
#include <QString>
#include <FeedContext.h>
#include <RelayConfig.h>
#include <ObsControlRelay.h>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QTimer>

class API_Endpoint final {
public:
	~API_Endpoint();
	API_Endpoint(const API_Endpoint &) = delete;
	API_Endpoint &operator=(const API_Endpoint &) = delete;

	static API_Endpoint &getInstance();
	static bool postToEventLoop(std::function<void()> operation);
	static bool prepareAccessKey(const QString &configDirectory, bool regenerate, QString &key, QString &error,
				     bool &generated, const QString &fileName = QStringLiteral("api-key"));
	bool start(const std::filesystem::path &configDirectory, const RelayConfig &config);
	void stop();

private:
	static constexpr size_t c_maxLongPollWaiters = 16;
	static constexpr int c_publicIpTimeoutMs = 5000;
	static constexpr int c_publicIpRefreshIntervalMs = 5 * 60 * 1000;
	static constexpr qint64 c_maxKeyFileBytes = 1024;
	static constexpr size_t c_accessKeyWordCount = 8;
	static constexpr size_t c_httpBaseThreads = 8;
	static constexpr size_t c_httpMaxThreads = 32;
	static constexpr int c_httpTimeoutSec = 5;
	static constexpr size_t c_maxPayloadBytes = 64 * 1024;
	static constexpr int c_maxLongPollWaitMs = 25000;
	static constexpr int c_longPollSliceMs = 500;
	static constexpr int c_httpStatusClassDivisor = 100;
	static constexpr int c_httpSuccessClass = 2;

	API_Endpoint() = default;
	static void rejectFeedRequest(httplib::Response &res, const std::string &message);
	static bool isHttpSuccess(const QVariant &status);
	static bool readAccessKey(const QString &path, QString &key, QString &error);
	static bool parseFeed(const httplib::Request &req, std::string &protocol, std::string &streamKey,
			      std::string &error);
	static StreamProtocol feedProtocol(const std::string &protocol);
	void startFeed(const std::string &protocol, const std::string &streamKey, const std::string &host);
	void stopFeed(const std::string &streamKey);
	void refreshPublicIp();
	void registerEndpoints();
	bool authorize(const httplib::Request &req, httplib::Response &res) const;
	static bool authorizeKey(const httplib::Request &req, httplib::Response &res, const QString &path);

	std::unique_ptr<httplib::SSLServer> m_server;
	std::thread m_httpThread;
	QString m_keyPath;
	QString m_obsKeyPath;
	std::unique_ptr<ObsControlRelay> m_obsControl;
	std::string m_publicHost;
	QString m_publicIpUrl;
	std::unique_ptr<QNetworkAccessManager> m_publicIpNetwork;
	QPointer<QNetworkReply> m_publicIpReply;
	std::unique_ptr<QTimer> m_publicIpTimer;

	struct FeedInfo {
		std::string protocol;
		std::string status;
		std::string error;
		std::string link;
		bool available{false};
	};

	std::unique_ptr<MediamtxManager> m_mediaManager;
	QString m_goIrlPath;
	RelayConfig m_config;
	std::map<std::string, FeedContext *> m_contexts;
	std::mutex m_feedsMutex;
	std::condition_variable m_feedsCondition;
	size_t m_activeWaiters{0};
	bool m_stopping{false};
	std::map<std::string, FeedInfo> m_feeds;
};
