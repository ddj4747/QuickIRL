#pragma once

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <QString>
#include <plugin-support.h>
#include <MediamtxManager.h>
#include <SRT_FrameReceiver.h>
#include <StreamHandler.h>
#include <PortForwardUtils.h>
#include <ConnectionHandler.h>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#ifndef NO_DISCARD
#define NO_DISCARD [[nodiscard]]
#endif

class QObject;

class PluginSource {
public:
	static void registerType();
	static obs_source_t *create(const QString &name);
	static PluginSource *fromSource(obs_source_t *source);
	static const char *id();
	static void prepareForShutdown();
	static void refreshConnections();
	static std::vector<std::pair<std::string, uint64_t>> getBitrates();
	static std::vector<std::string> sourceNames();

	struct StreamStats {
		uint64_t bitrate = 0;
		uint32_t width = 0;
		uint32_t height = 0;
		AVCodecID codec = AV_CODEC_ID_NONE;
	};

	static std::optional<uint64_t> bitrateForName(const std::string &name);
	static std::optional<StreamStats> statsForName(const std::string &name);

	NO_DISCARD obs_source_t *getSource() const;
	NO_DISCARD uint64_t getBitrate() const;
	NO_DISCARD AVCodecID videoCodec() const;
	NO_DISCARD bool active() const;

	PluginSource(const PluginSource &) = delete;
	PluginSource &operator=(const PluginSource &) = delete;

private:
	PluginSource(obs_data_t *settings, obs_source_t *source);
	~PluginSource();

	static const char *OnGetName(void *type_data);
	static void *OnCreate(obs_data_t *settings, obs_source_t *source);
	static void OnDestroy(void *data);
	static uint32_t OnGetWidth(void *data);
	static uint32_t OnGetHeight(void *data);
	static obs_properties_t *OnGetProperties(void *data);
	static void OnGetDefaults(obs_data_t *settings);
	static void OnUpdate(void *data, obs_data_t *settings);
	static void OnActivate(void *data);
	static void OnDeactivate(void *data);

	NO_DISCARD uint32_t width() const;
	NO_DISCARD uint32_t height() const;

	static bool readSettings(obs_data_t *settings, PluginSource *source);
	static bool isPullProtocol(const char *protocol);
	static std::string generateStreamId();

	void startReceiver();
	void stopReceiver();
	void startFrameReceiver();
	void stopFrameReceiver();
	void destroyConnectionHandler();
	void destroyStreamHandler();
	void startStreamHandler();
	void prepareInstanceForShutdown();

	void onStreamReady(const QString &streamId, const QString &publishUrl);
	void onStreamAvailable(const QString &streamId);
	void onStreamUnavailable(const QString &streamId);
	void onStreamStopped(const QString &streamId);
	void onStreamError(const QString &streamId, const QString &error);
	void setConnectionError(const QString &error);
	void clearGeneratedStreamUrl();
	void updateProperties() const;
	NO_DISCARD QString larixLink() const;
	NO_DISCARD QString irlProLink() const;
	NO_DISCARD QString moblinLink() const;
	NO_DISCARD QString connectionLink(const QString &scheme) const;

	static constexpr uint16_t c_rtspPort = 8554;
	static constexpr int c_defaultSrtLatencyMs = 1000;
	static constexpr int c_minSrtLatencyMs = 100;
	static constexpr int c_maxSrtLatencyMs = 5000;
	static constexpr int c_srtLatencyStepMs = 50;
	static constexpr int c_qrKeyframeIntervalSec = 1;
	static constexpr int c_qrRowOffsetAfterStreamUrl = 2;
	static constexpr uint32_t c_defaultVideoWidth = 1280;
	static constexpr uint32_t c_defaultVideoHeight = 720;
	static constexpr int c_videoWidthShift = 32;
	static constexpr const char *c_qrNamePrefix = "pluginSourceQr";

	static void deleteOnOwningThread(QObject *object);
	void copySettingToClipboard(const char *key) const;
	static bool onCopyStreamIdClicked(obs_properties_t *props, obs_property_t *property, void *data);
	static bool onCopyStreamUrlClicked(obs_properties_t *props, obs_property_t *property, void *data);
	static bool onOpenConnectionSettingsClicked(obs_properties_t *props, obs_property_t *property, void *data);
	static bool onRetryConnectionClicked(obs_properties_t *props, obs_property_t *property, void *data);
	static bool updatePullProperties(void *data, obs_properties_t *props, obs_property_t *property,
					 obs_data_t *settings);
	static void attachAppQrCodes(const QString &larixLink, const QString &moblinLink, const QString &irlProLink,
				     bool show);
	void scheduleAppQrCodes(bool show) const;

	struct Lifetime {
		std::recursive_mutex mutex;
		bool alive{true};
		uint64_t generation{0};
	};

	template<typename... Args> auto guarded(void (PluginSource::*method)(Args...));
	template<typename Handler> void connectHandlerSignals(Handler *handler);

	obs_source_t *m_source = nullptr;
	std::shared_ptr<Lifetime> m_lifetime{std::make_shared<Lifetime>()};
	std::atomic<uint64_t> m_videoSize{(static_cast<uint64_t>(c_defaultVideoWidth) << c_videoWidthShift) |
					  c_defaultVideoHeight};
	bool m_activated{false};
	bool m_running{false};
	bool m_destroying{false};
	std::string m_streamId;
	std::string m_streamUrl;
	int m_srtLatencyMs{c_defaultSrtLatencyMs};
	bool m_forceSoftwareVideoDecoder{false};
	QString m_connectionError;
	mutable std::mutex m_connectionErrorMutex;
	StreamProtocol m_protocol{};

	ConnectionHandler *m_connectionHandler{nullptr};
	SRT_FrameReceiver *m_frameReceiver{nullptr};
	mutable std::mutex m_frameReceiverMutex;
	StreamHandler *m_streamHandler{nullptr};
	std::string m_streamHandlerStreamId;

	std::map<AVCodecID, std::vector<DecoderInfo>> m_decoderInfos;
	std::map<AVCodecID, const AVCodec *> m_selectedCodecs;

	static std::mutex s_instancesMutex;
	static std::set<PluginSource *> s_instances;
	static std::atomic<bool> s_shutdownPrepared;
};
