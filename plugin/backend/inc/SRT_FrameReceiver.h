#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <obs-module.h>

#include <FFmpegCodecUtils.h>
#include <map>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
}

constexpr std::array<AVCodecID, 7> c_videoCodecs = {
	AV_CODEC_ID_H264, AV_CODEC_ID_HEVC,  AV_CODEC_ID_AV1,   AV_CODEC_ID_VP9,
	AV_CODEC_ID_VP8,  AV_CODEC_ID_MPEG4, AV_CODEC_ID_MJPEG,
};

constexpr std::array<AVCodecID, 10> c_audioCodecs = {
	AV_CODEC_ID_AAC, AV_CODEC_ID_OPUS, AV_CODEC_ID_MP3,    AV_CODEC_ID_FLAC,      AV_CODEC_ID_ALAC,
	AV_CODEC_ID_AC3, AV_CODEC_ID_EAC3, AV_CODEC_ID_VORBIS, AV_CODEC_ID_PCM_S16LE, AV_CODEC_ID_PCM_S24LE,
};

struct AVFormatContextDeleter {
	void operator()(AVFormatContext *ctx) const {
		if (ctx)
			avformat_close_input(&ctx);
	}
};

using AVFormatContextPtr = std::unique_ptr<AVFormatContext, AVFormatContextDeleter>;

struct AVCodecContextDeleter {
	void operator()(AVCodecContext *ctx) const {
		if (ctx)
			avcodec_free_context(&ctx);
	}
};

using AVCodecContextPtr = std::unique_ptr<AVCodecContext, AVCodecContextDeleter>;

struct AVPacketDeleter {
	void operator()(AVPacket *p) const { av_packet_free(&p); }
};

using AVPacketPtr = std::unique_ptr<AVPacket, AVPacketDeleter>;

struct AVFrameDeleter {
	void operator()(AVFrame *f) const { av_frame_free(&f); }
};

using AVFramePtr = std::unique_ptr<AVFrame, AVFrameDeleter>;

struct SwsContextDeleter {
	void operator()(SwsContext *c) const { sws_freeContext(c); }
};

using SwsContextPtr = std::unique_ptr<SwsContext, SwsContextDeleter>;

struct SwrContextDeleter {
	void operator()(SwrContext *c) const { swr_free(&c); }
};

using SwrContextPtr = std::unique_ptr<SwrContext, SwrContextDeleter>;

struct ConvertedAudio {
	uint8_t *data[AV_NUM_DATA_POINTERS] = {};
	int capacity = 0;
	int channels = 0;

	ConvertedAudio() = default;
	ConvertedAudio(const ConvertedAudio &) = delete;
	ConvertedAudio &operator=(const ConvertedAudio &) = delete;

	void reset();
	~ConvertedAudio();
};

struct ScaledBuffer {
	static constexpr int c_planeCount = 4;

	uint8_t *data[c_planeCount] = {nullptr, nullptr, nullptr, nullptr};
	int lineSize[c_planeCount] = {0, 0, 0, 0};
	int width = 0;
	int height = 0;
	AVPixelFormat srcFormat = AV_PIX_FMT_NONE;

	ScaledBuffer() = default;
	ScaledBuffer(const ScaledBuffer &) = delete;
	ScaledBuffer &operator=(const ScaledBuffer &) = delete;

	void reset();
	~ScaledBuffer();
};

#ifndef NO_DISCARD
#define NO_DISCARD [[nodiscard]]
#endif

class SRT_FrameReceiver {
public:
	enum class Transport : uint8_t { SRT, RTSP };

	SRT_FrameReceiver() = delete;
	SRT_FrameReceiver(const SRT_FrameReceiver &) = delete;
	SRT_FrameReceiver &operator=(const SRT_FrameReceiver &) = delete;
	SRT_FrameReceiver(SRT_FrameReceiver &&) = delete;
	SRT_FrameReceiver &operator=(SRT_FrameReceiver &&) = delete;

	explicit SRT_FrameReceiver(uint16_t port, std::string streamID, std::map<AVCodecID, const AVCodec *> codecs,
				   std::string host = "127.0.0.1", Transport transport = Transport::SRT);
	~SRT_FrameReceiver();

	void connectReceiver(std::function<void(const obs_source_frame &)> &&frameCallback,
			     std::function<void(const obs_source_audio &)> &&audioCallback,
			     bool forceSoftwareVideoDecoder = false);
	void disconnectReceiver();

	NO_DISCARD bool active();
	uint32_t getBitrate();
	NO_DISCARD int videoCodec() const;

private:
	struct StreamClock {
		bool anchored = false;
		int64_t anchorPtsNs = 0;
		uint64_t anchorSysNs = 0;

		void reset() {
			anchored = false;
			anchorPtsNs = 0;
			anchorSysNs = 0;
		}
	};

	enum class HwTransferMode : uint8_t { Probe, DirectMap, CopyTransfer };

	enum class WorkerStage : uint8_t {
		Starting,
		OpeningStream,
		ReadingPacket,
		SendingVideoPacket,
		RetryingVideoPacket,
		ReceivingVideoFrame,
		RecoveringVideoDecoder,
		SwitchingToSoftwareDecoding,
		TransferringVideoFrame,
		OutputtingVideoToObs,
		DecodingAudio,
		RetryingAudioPacket,
		ReceivingAudioFrame,
		OutputtingAudioToObs,
		ClosingStream,
		ReleasingHardwareDevices,
	};

	static const char *workerStageName(WorkerStage stage);

	void stopReceiver();
	void closeStream();

	void receiveThread(const std::stop_token &token);
	bool openStream();
	bool discoverDecoders();
	bool openVideoDecoder(const AVCodecParameters *parameters);
	bool openAudioDecoder(const AVCodecParameters *parameters);
	bool configureHardwareDecoder(AVCodecContext *codecContext, const AVCodec *codec);
	static AVPixelFormat selectHardwareFormat(AVCodecContext *codecContext, const AVPixelFormat *formats);
	bool transferHardwareFrame(AVFrame *input, AVFrame *&output, bool &unmapAfterUse);
	void drainVideoFrames(AVFrame *frame, bool &videoDecodedSinceOpen, int packetSize,
			      bool &reconnectWithSoftwareDecoder, int &receiveErrors, int &lastReceiveError);
	void drainAudioFrames(AVFrame *frame);
	bool recoverVideoDecoder(int lastError, bool &reconnectWithSoftwareDecoder);
	std::optional<uint64_t> computePresentationTimestamp(const AVFrame *frame, int streamIdx, bool isVideo);
	void logRateLimitedDecodeError(const char *action, int errorCode, uint64_t &lastLogNs);
	void flushVideoDecoder(AVFrame *frame, const std::stop_token &token);
	void flushAudioDecoder(AVFrame *frame, const std::stop_token &token);
	void submitFrame(AVFrame *frame);
	void submitAudio(AVFrame *frame);
	static bool geometryAllowed(int width, int height);
	static bool isHardwareFrame(const AVFrame *frame);
	static bool isLoopbackHost(const std::string &host);
	static const std::string &decoderWhitelist();
	void resetHardwareDecoder();
	void releaseHardwareDeviceCache();

	static int ffmpegInterruptCallback(void *opaque);
	static void logFfmpegError(int level, const char *action, int errorCode);
	static video_format ffmpegToObsFormat(AVPixelFormat format);
	static audio_format ffmpegToObsAudioFormat(AVSampleFormat format);
	static speaker_layout ffmpegToObsSpeakers(int channels);
	static bool codecAllowed(AVCodecID codecId);
	static bool audioCodecAllowed(AVCodecID codecId);
	static const AVCodec *findSoftwareDecoder(AVCodecID codecId);
	static void setObsColorMetadata(obs_source_frame &obsFrame, const AVFrame *frame);

	static constexpr std::chrono::milliseconds c_reconnectRetryMin{100};
	static constexpr std::chrono::milliseconds c_reconnectRetryMax{1000};
	static constexpr int c_maxWidth = 4096;
	static constexpr int c_maxHeight = 4096;
	static constexpr int64_t c_maxPixels = 3840LL * 2160;
	static constexpr int c_mingwEtimedout = -138;
	static constexpr int c_frameBufferAlignment = 32;
	static constexpr int c_yuv420PlaneCount = 3;
	static constexpr uint64_t c_bitsPerByte = 8ULL;
	static constexpr uint64_t c_nsPerSecond = 1'000'000'000ULL;
	static constexpr int c_nsPerSecondInt = 1'000'000'000;
	static constexpr uint64_t c_defaultVideoFrameNs = 33'333'333ULL;
	static constexpr uint64_t c_bitrateSteadyWindowNs = 500'000'000ULL;
	static constexpr uint64_t c_bitrateInitialWindowNs = 100'000'000ULL;
	static constexpr uint64_t c_errorLogIntervalNs = 2'000'000'000ULL;
	static constexpr uint64_t c_catchUpLogIntervalNs = 5'000'000'000ULL;
	static constexpr int c_maxConsecutiveVideoErrors = 3;
	static constexpr int c_maxVideoFlushesBeforeReopen = 2;
	static constexpr int c_maxVideoReopensBeforeFallback = 2;
	static constexpr int64_t c_maxClockDriftNs = 1'500'000'000LL;
	static constexpr uint64_t c_audioLeadNs = 45'000'000ULL;
	static constexpr int64_t c_lagToleranceNs = 20'000'000LL;
	static constexpr int64_t c_maxBurstAheadNs = 140'000'000LL;
	static constexpr uint64_t c_minVideoStepNs = 5'000'000ULL;
	static constexpr uint64_t c_maxVideoStepNs = 80'000'000ULL;
	static constexpr uint64_t c_obsResetJumpNs = 2'100'000'000ULL;
	static constexpr uint64_t c_backwardsResetNs = 500'000'000ULL;
	static constexpr int64_t c_rtspFallbackAnalyzeDurationUs = 500'000;
	static constexpr const char *c_rtspTimeoutUs = "20000000";
	static constexpr const char *c_srtLoopbackLatencyUs = "20000";
	static constexpr const char *c_srtRemoteLatencyUs = "250000";
	static constexpr const char *c_srtConnectTimeoutMs = "5000";
	static constexpr const char *c_srtProbeSizeBytes = "8388608";

	std::function<void(const obs_source_frame &)> m_frameCallback;
	std::function<void(const obs_source_audio &)> m_audioCallback;

	std::string m_streamID;
	std::string m_host;
	std::map<AVCodecID, const AVCodec *> m_codecs;
	Transport m_transport{Transport::SRT};

	std::mutex m_mutex;
	std::mutex m_retryMutex;
	std::condition_variable_any m_retryCv;

	std::atomic<bool> m_active{false};
	std::atomic<bool> m_interruptStop{false};
	std::atomic<WorkerStage> m_workerStage{WorkerStage::Starting};
	std::jthread m_frameReceiverThread{};
	uint16_t m_port{0};

	AVCodecContextPtr m_avCodecContext;
	AVCodecContextPtr m_avAudioCodecContext;
	AVFormatContextPtr m_avFormatContext;
	AVFramePtr m_cpuTransferFrame;
	AVBufferRef *m_hwDeviceContext = nullptr;
	std::map<AVHWDeviceType, AVBufferRef *> m_hwDeviceCache;
	std::set<AVHWDeviceType> m_failedHwDeviceTypes;
	AVPixelFormat m_hardwarePixelFormat = AV_PIX_FMT_NONE;
	HwTransferMode m_hwTransferMode{HwTransferMode::Probe};
	AVPixelFormat m_hwTransferSwFormat = AV_PIX_FMT_NONE;
	int m_hwTransferWidth = 0;
	int m_hwTransferHeight = 0;
	bool m_usingHardwareDecoder = false;
	bool m_loggedHardwareFrameTransfer = false;
	bool m_forceSoftwareVideoDecoder = false;
	bool m_audioDecoderFailed = false;
	unsigned int m_discoveredStreamCount = 0;
	SwsContextPtr m_swsContext;
	ScaledBuffer m_scaledBuffer;
	SwrContextPtr m_swrContext;
	ConvertedAudio m_convertedAudio;
	AVSampleFormat m_swrSrcFormat = AV_SAMPLE_FMT_NONE;
	AVChannelLayout m_swrSrcLayout{};

	int m_swrSrcRate = 0;
	int m_swrSrcChannels = 0;
	int m_videoStreamIdx = -1;
	int m_audioStreamIdx = -1;

	StreamClock m_sharedClock;
	StreamClock m_videoFallbackClock;
	StreamClock m_audioFallbackClock;
	uint64_t m_lastVideoObsTs = 0;
	uint64_t m_lastAudioObsTs = 0;
	int64_t m_lastVideoPtsNs = AV_NOPTS_VALUE;
	uint64_t m_estimatedVideoFrameNs = c_defaultVideoFrameNs;

	int m_consecutiveVideoErrors = 0;
	int m_videoFlushesSinceFrame = 0;
	int m_videoReopensSinceFrame = 0;
	uint64_t m_lastVideoErrorLogNs = 0;
	uint64_t m_lastAudioErrorLogNs = 0;
	uint64_t m_lastCorruptLogNs = 0;
	uint64_t m_lastCatchUpLogNs = 0;

	std::atomic<uint64_t> m_bitCount{0};
	std::atomic<uint64_t> m_bitrateLastCheck{0};
	std::atomic<uint32_t> m_lastBitrate{0};
	std::atomic<bool> m_videoDecoded{false};
	std::atomic<int> m_videoCodecId{AV_CODEC_ID_NONE};
};
