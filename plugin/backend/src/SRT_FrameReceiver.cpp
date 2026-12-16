#include <SRT_FrameReceiver.h>

#include <algorithm>
#include <plugin-support.h>
#include <util/platform.h>
#include <util/threading.h>
#include <media-io/video-io.h>

#include <chrono>
#include <cerrno>
#include <cstdlib>
#include <format>
#include <utility>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/samplefmt.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
}

// ReSharper disable once CppParameterMayBeConstPtrOrRef
int SRT_FrameReceiver::ffmpegInterruptCallback(void *opaque) {
	const auto *stop = static_cast<const std::atomic<bool> *>(opaque);
	return (stop != nullptr && stop->load()) ? 1 : 0;
}

void SRT_FrameReceiver::logFfmpegError(const int level, const char *action, const int errorCode) {
	// FFmpeg built with MinGW reports ETIMEDOUT as -138, which av_strerror does not name.
	if (errorCode == -138) {
		obs_log(level, "SRT_FrameReceiver: %s: connection timed out", action);
		return;
	}

	char errorBuffer[AV_ERROR_MAX_STRING_SIZE] = {};
	av_strerror(errorCode, errorBuffer, sizeof(errorBuffer));
	obs_log(level, "SRT_FrameReceiver: %s: %s", action, errorBuffer);
}

video_format SRT_FrameReceiver::ffmpegToObsFormat(const AVPixelFormat format) {
	switch (format) {
	case AV_PIX_FMT_YUV420P:
	case AV_PIX_FMT_YUVJ420P:
		return VIDEO_FORMAT_I420;
	case AV_PIX_FMT_NV12:
		return VIDEO_FORMAT_NV12;
	case AV_PIX_FMT_YUYV422:
		return VIDEO_FORMAT_YUY2;
	case AV_PIX_FMT_UYVY422:
		return VIDEO_FORMAT_UYVY;
	case AV_PIX_FMT_YVYU422:
		return VIDEO_FORMAT_YVYU;
	case AV_PIX_FMT_YUV422P:
	case AV_PIX_FMT_YUVJ422P:
		return VIDEO_FORMAT_I422;
	case AV_PIX_FMT_YUV444P:
	case AV_PIX_FMT_YUVJ444P:
		return VIDEO_FORMAT_I444;
	case AV_PIX_FMT_YUVA420P:
		return VIDEO_FORMAT_I40A;
	case AV_PIX_FMT_YUVA422P:
		return VIDEO_FORMAT_I42A;
	case AV_PIX_FMT_YUVA444P:
		return VIDEO_FORMAT_YUVA;
	case AV_PIX_FMT_P010LE:
		return VIDEO_FORMAT_P010;
	case AV_PIX_FMT_YUV420P10LE:
		return VIDEO_FORMAT_I010;
	case AV_PIX_FMT_YUV422P10LE:
		return VIDEO_FORMAT_I210;
	case AV_PIX_FMT_BGRA:
		return VIDEO_FORMAT_BGRA;
	case AV_PIX_FMT_BGR0:
		return VIDEO_FORMAT_BGRX;
	case AV_PIX_FMT_RGBA:
		return VIDEO_FORMAT_RGBA;
	case AV_PIX_FMT_GRAY8:
		return VIDEO_FORMAT_Y800;
	default:
		return VIDEO_FORMAT_NONE;
	}
}

audio_format SRT_FrameReceiver::ffmpegToObsAudioFormat(const AVSampleFormat format) {
	switch (format) {
	case AV_SAMPLE_FMT_U8P:
		return AUDIO_FORMAT_U8BIT_PLANAR;
	case AV_SAMPLE_FMT_U8:
		return AUDIO_FORMAT_U8BIT;
	case AV_SAMPLE_FMT_FLTP:
		return AUDIO_FORMAT_FLOAT_PLANAR;
	case AV_SAMPLE_FMT_FLT:
		return AUDIO_FORMAT_FLOAT;
	case AV_SAMPLE_FMT_S16P:
		return AUDIO_FORMAT_16BIT_PLANAR;
	case AV_SAMPLE_FMT_S16:
		return AUDIO_FORMAT_16BIT;
	case AV_SAMPLE_FMT_S32P:
		return AUDIO_FORMAT_32BIT_PLANAR;
	case AV_SAMPLE_FMT_S32:
		return AUDIO_FORMAT_32BIT;
	default:
		return AUDIO_FORMAT_UNKNOWN;
	}
}

speaker_layout SRT_FrameReceiver::ffmpegToObsSpeakers(const int channels) {
	switch (channels) {
	case 1:
		return SPEAKERS_MONO;
	case 2:
		return SPEAKERS_STEREO;
	case 3:
		return SPEAKERS_2POINT1;
	case 4:
		return SPEAKERS_4POINT0;
	case 5:
		return SPEAKERS_4POINT1;
	case 6:
		return SPEAKERS_5POINT1;
	case 8:
		return SPEAKERS_7POINT1;
	default:
		return SPEAKERS_UNKNOWN;
	}
}

bool SRT_FrameReceiver::codecAllowed(const AVCodecID codecId) {
	return std::ranges::contains(c_videoCodecs, codecId);
}

bool SRT_FrameReceiver::audioCodecAllowed(const AVCodecID codecId) {
	return std::ranges::contains(c_audioCodecs, codecId);
}

const AVCodec *SRT_FrameReceiver::findSoftwareDecoder(const AVCodecID codecId) {
	constexpr int hardwareCaps = AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID;
	const AVCodec *defaultDecoder = avcodec_find_decoder(codecId);
	if (defaultDecoder != nullptr && (defaultDecoder->capabilities & hardwareCaps) == 0) {
		return defaultDecoder;
	}

	void *iterator = nullptr;
	while (const AVCodec *codec = av_codec_iterate(&iterator)) {
		if (av_codec_is_decoder(codec) && codec->id == codecId &&
		    (codec->capabilities & hardwareCaps) == 0) {
			return codec;
		}
	}

	return nullptr;
}

void SRT_FrameReceiver::setObsColorMetadata(obs_source_frame &obsFrame, const AVFrame *frame) {
	const auto pixFmt = static_cast<AVPixelFormat>(frame->format);
	const bool isJpegPixFmt = pixFmt == AV_PIX_FMT_YUVJ420P || pixFmt == AV_PIX_FMT_YUVJ422P ||
				  pixFmt == AV_PIX_FMT_YUVJ444P;

	video_colorspace colorSpace = VIDEO_CS_709;
	video_trc trc = VIDEO_TRC_DEFAULT;
	if (frame->color_trc == AVCOL_TRC_SMPTE2084) {
		colorSpace = VIDEO_CS_2100_PQ;
		trc = VIDEO_TRC_PQ;
	} else if (frame->color_trc == AVCOL_TRC_ARIB_STD_B67) {
		colorSpace = VIDEO_CS_2100_HLG;
		trc = VIDEO_TRC_HLG;
	} else if (frame->colorspace == AVCOL_SPC_SMPTE170M || frame->colorspace == AVCOL_SPC_BT470BG) {
		colorSpace = VIDEO_CS_601;
	} else if (frame->colorspace == AVCOL_SPC_RGB) {
		colorSpace = VIDEO_CS_SRGB;
	}

	const video_range_type range =
		(frame->color_range == AVCOL_RANGE_JPEG ||
		 (frame->color_range == AVCOL_RANGE_UNSPECIFIED && isJpegPixFmt))
			? VIDEO_RANGE_FULL
			: VIDEO_RANGE_PARTIAL;

	obsFrame.full_range = range == VIDEO_RANGE_FULL;
	obsFrame.trc = static_cast<uint8_t>(trc);
	(void)video_format_get_parameters_for_format(colorSpace, range, obsFrame.format, obsFrame.color_matrix,
						     obsFrame.color_range_min, obsFrame.color_range_max);
}

void ScaledBuffer::reset() {
	if (data[0])
		av_freep(&data[0]);

	data[1] = data[2] = data[3] = nullptr;
	lineSize[0] = lineSize[1] = lineSize[2] = lineSize[3] = 0;
	width = 0;
	height = 0;
	srcFormat = AV_PIX_FMT_NONE;
}

ScaledBuffer::~ScaledBuffer() {
	reset();
}

void ConvertedAudio::reset() {
	if (data[0])
		av_freep(&data[0]);

	for (int i = 0; i < AV_NUM_DATA_POINTERS; i++) {
		data[i] = nullptr;
	}

	capacity = 0;
	channels = 0;
}

ConvertedAudio::~ConvertedAudio() {
	reset();
}

bool SRT_FrameReceiver::geometryAllowed(const int width, const int height) {
	if (width <= 0 || height <= 0)
		return false;

	if (width > c_maxWidth || height > c_maxHeight)
		return false;

	return static_cast<int64_t>(width) * static_cast<int64_t>(height) <= c_maxPixels;
}

bool SRT_FrameReceiver::isHardwareFrame(const AVFrame *frame) {
	if (!frame) {
		return false;
	}

	const auto format = static_cast<AVPixelFormat>(frame->format);
	const AVPixFmtDescriptor *descriptor = av_pix_fmt_desc_get(format);
	return frame->hw_frames_ctx != nullptr ||
	       (descriptor != nullptr && (descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL) != 0);
}

AVPixelFormat SRT_FrameReceiver::selectHardwareFormat(AVCodecContext *codecContext, const AVPixelFormat *formats) {
	const auto *receiver = static_cast<const SRT_FrameReceiver *>(codecContext->opaque);
	if (receiver != nullptr && receiver->m_hardwarePixelFormat != AV_PIX_FMT_NONE) {
		for (const AVPixelFormat *format = formats; *format != AV_PIX_FMT_NONE; ++format) {
			if (*format == receiver->m_hardwarePixelFormat) {
				return *format;
			}
		}
	}

	for (const AVPixelFormat *format = formats; *format != AV_PIX_FMT_NONE; ++format) {
		const AVPixFmtDescriptor *descriptor = av_pix_fmt_desc_get(*format);
		if (descriptor != nullptr && (descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0) {
			return *format;
		}
	}

	return AV_PIX_FMT_NONE;
}

bool SRT_FrameReceiver::isLoopbackHost(const std::string &host) {
	return host == "127.0.0.1" || host == "::1" || host == "localhost";
}

const std::string &SRT_FrameReceiver::decoderWhitelist() {
	static const std::string whitelist = []() {
		std::string result;
		void *codecIterator = nullptr;

		while (const AVCodec *codec = av_codec_iterate(&codecIterator)) {
			if (av_codec_is_decoder(codec) && (codecAllowed(codec->id) || audioCodecAllowed(codec->id))) {
				if (!result.empty()) {
					result += ',';
				}

				result += codec->name;
			}
		}

		return result;
	}();

	return whitelist;
}

void SRT_FrameReceiver::resetHardwareDecoder() {
	av_buffer_unref(&m_hwDeviceContext);
	m_hardwarePixelFormat = AV_PIX_FMT_NONE;
	m_hwTransferMode = HwTransferMode::Probe;
	m_hwTransferSwFormat = AV_PIX_FMT_NONE;
	m_hwTransferWidth = 0;
	m_hwTransferHeight = 0;
	m_usingHardwareDecoder = false;
	m_loggedHardwareFrameTransfer = false;
}

void SRT_FrameReceiver::releaseHardwareDeviceCache() {
	for (std::pair<const AVHWDeviceType, AVBufferRef *> &entry : m_hwDeviceCache) {
		av_buffer_unref(&entry.second);
	}
	m_hwDeviceCache.clear();
	m_failedHwDeviceTypes.clear();
}

bool SRT_FrameReceiver::configureHardwareDecoder(AVCodecContext *codecContext, const AVCodec *codec) {
	resetHardwareDecoder();

	for (int configIndex = 0;; ++configIndex) {
		const AVCodecHWConfig *config = avcodec_get_hw_config(codec, configIndex);
		if (config == nullptr) {
			break;
		}

		if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) == 0 ||
		    config->device_type == AV_HWDEVICE_TYPE_NONE) {
			continue;
		}

		// Avoid the DXVA2 path implicated in Windows HEVC stalls. A blocked GPU call
		// cannot be interrupted by the network callback.
		if (codec->id == AV_CODEC_ID_HEVC && config->device_type == AV_HWDEVICE_TYPE_DXVA2) {
			continue;
		}

		if (m_failedHwDeviceTypes.contains(config->device_type)) {
			continue;
		}

		AVBufferRef *deviceContext = nullptr;
		const std::map<AVHWDeviceType, AVBufferRef *>::iterator cached =
			m_hwDeviceCache.find(config->device_type);
		if (cached != m_hwDeviceCache.end() && cached->second != nullptr) {
			deviceContext = av_buffer_ref(cached->second);
		} else {
			AVBufferRef *createdContext = nullptr;
			const int ret =
				av_hwdevice_ctx_create(&createdContext, config->device_type, nullptr, nullptr, 0);
			if (ret < 0) {
				m_failedHwDeviceTypes.insert(config->device_type);
				const char *deviceName = av_hwdevice_get_type_name(config->device_type);
				char errorBuffer[AV_ERROR_MAX_STRING_SIZE] = {};
				av_strerror(ret, errorBuffer, sizeof(errorBuffer));
				obs_log(LOG_DEBUG, "SRT_FrameReceiver: could not initialize %s hardware device: %s",
					deviceName ? deviceName : "unknown", errorBuffer);
				continue;
			}

			m_hwDeviceCache.emplace(config->device_type, createdContext);
			deviceContext = av_buffer_ref(createdContext);
		}

		if (!deviceContext) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: could not retain cached hardware device context");
			continue;
		}

		AVBufferRef *decoderDeviceContext = av_buffer_ref(deviceContext);
		if (!decoderDeviceContext) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: could not retain hardware device context");
			av_buffer_unref(&deviceContext);
			continue;
		}

		m_hwDeviceContext = deviceContext;
		codecContext->hw_device_ctx = decoderDeviceContext;
		codecContext->opaque = this;
		codecContext->get_format = selectHardwareFormat;
		m_hardwarePixelFormat = config->pix_fmt;
		m_usingHardwareDecoder = true;

		const char *deviceName = av_hwdevice_get_type_name(config->device_type);
		obs_log(LOG_INFO, "SRT_FrameReceiver: using %s hardware decoding for %s",
			deviceName ? deviceName : "unknown", codec->name);

		return true;
	}

	return false;
}

bool SRT_FrameReceiver::transferHardwareFrame(AVFrame *input, AVFrame *&output, bool &unmapAfterUse) {
	output = input;
	unmapAfterUse = false;
	if (!isHardwareFrame(input)) {
		return true;
	}

	if (!input->hw_frames_ctx) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: received a hardware frame without a transfer context");
		return false;
	}

	if (!m_cpuTransferFrame) {
		m_cpuTransferFrame.reset(av_frame_alloc());
	}

	if (!m_cpuTransferFrame) {
		obs_log(LOG_ERROR, "SRT_FrameReceiver: failed to allocate CPU transfer frame");
		return false;
	}

	auto copyColorMetadata = [](AVFrame *dst, const AVFrame *src) {
		dst->colorspace = src->colorspace;
		dst->color_range = src->color_range;
		dst->color_trc = src->color_trc;
		dst->color_primaries = src->color_primaries;
		dst->width = src->width;
		dst->height = src->height;
	};

	// Only VideoToolbox frames live in ordinary (unified) memory. DXVA2/D3D11VA/VAAPI/CUDA "maps" lock a
	// video-memory surface and return uncached memory that OBS would then copy slowly while holding its
	// async-frame lock, stalling OBS's video thread. Those go through av_hwframe_transfer_data instead.
	if (m_hwTransferMode == HwTransferMode::Probe && input->format != AV_PIX_FMT_VIDEOTOOLBOX) {
		m_hwTransferMode = HwTransferMode::CopyTransfer;
	}

	if (m_hwTransferMode == HwTransferMode::Probe || m_hwTransferMode == HwTransferMode::DirectMap) {
		av_frame_unref(m_cpuTransferFrame.get());
		const int mapRet = av_hwframe_map(m_cpuTransferFrame.get(), input,
						  AV_HWFRAME_MAP_READ | AV_HWFRAME_MAP_DIRECT);
		if (mapRet == 0 && !isHardwareFrame(m_cpuTransferFrame.get())) {
			m_hwTransferMode = HwTransferMode::DirectMap;
			if (!m_loggedHardwareFrameTransfer) {
				const char *formatName =
					av_get_pix_fmt_name(static_cast<AVPixelFormat>(input->format));
				obs_log(LOG_INFO, "SRT_FrameReceiver: zero-copy mapping %s frames for OBS",
					formatName ? formatName : "hardware");
				m_loggedHardwareFrameTransfer = true;
			}
			copyColorMetadata(m_cpuTransferFrame.get(), input);
			output = m_cpuTransferFrame.get();
			unmapAfterUse = true;
			return true;
		}

		av_frame_unref(m_cpuTransferFrame.get());
		m_hwTransferMode = HwTransferMode::CopyTransfer;
	}

	if (!m_loggedHardwareFrameTransfer) {
		const char *formatName = av_get_pix_fmt_name(static_cast<AVPixelFormat>(input->format));
		obs_log(LOG_INFO, "SRT_FrameReceiver: transferring %s frames to CPU for OBS",
			formatName ? formatName : "hardware");
		m_loggedHardwareFrameTransfer = true;
	}

	// Pick the first OBS-direct software transfer format once per hw_frames_ctx geometry/format,
	// then reuse m_cpuTransferFrame's pixel buffer across frames (avoiding multi-MB alloc/free at 60fps).
	const auto *hwFramesCtx = reinterpret_cast<const AVHWFramesContext *>(input->hw_frames_ctx->data);
	const int targetWidth = hwFramesCtx && hwFramesCtx->width > 0 ? hwFramesCtx->width : input->width;
	const int targetHeight = hwFramesCtx && hwFramesCtx->height > 0 ? hwFramesCtx->height : input->height;

	if (m_hwTransferSwFormat == AV_PIX_FMT_NONE || m_hwTransferWidth != targetWidth ||
	    m_hwTransferHeight != targetHeight || m_cpuTransferFrame->format != m_hwTransferSwFormat ||
	    !m_cpuTransferFrame->buf[0] || !av_frame_is_writable(m_cpuTransferFrame.get())) {
		AVPixelFormat chosenFormat = AV_PIX_FMT_NONE;
		AVPixelFormat *formats = nullptr;
		if (av_hwframe_transfer_get_formats(input->hw_frames_ctx, AV_HWFRAME_TRANSFER_DIRECTION_FROM, &formats,
						    0) == 0 &&
		    formats != nullptr) {
			for (const AVPixelFormat *fmt = formats; *fmt != AV_PIX_FMT_NONE; ++fmt) {
				if (ffmpegToObsFormat(*fmt) != VIDEO_FORMAT_NONE) {
					chosenFormat = *fmt;
					break;
				}
			}
			if (chosenFormat == AV_PIX_FMT_NONE) {
				chosenFormat = formats[0];
			}
			av_free(formats);
		} else if (hwFramesCtx && hwFramesCtx->sw_format != AV_PIX_FMT_NONE) {
			chosenFormat = hwFramesCtx->sw_format;
		}

		av_frame_unref(m_cpuTransferFrame.get());
		m_hwTransferSwFormat = chosenFormat;
		m_hwTransferWidth = 0;
		m_hwTransferHeight = 0;
		if (chosenFormat != AV_PIX_FMT_NONE) {
			m_cpuTransferFrame->format = chosenFormat;
			m_cpuTransferFrame->width = targetWidth;
			m_cpuTransferFrame->height = targetHeight;
			if (av_frame_get_buffer(m_cpuTransferFrame.get(), 32) < 0) {
				av_frame_unref(m_cpuTransferFrame.get());
				m_hwTransferSwFormat = AV_PIX_FMT_NONE;
			} else {
				m_hwTransferWidth = targetWidth;
				m_hwTransferHeight = targetHeight;
			}
		}
	} else {
		// Restore the allocated surface dimensions before transfer (copyColorMetadata sets visible dims).
		m_cpuTransferFrame->width = targetWidth;
		m_cpuTransferFrame->height = targetHeight;
	}

	const int ret = av_hwframe_transfer_data(m_cpuTransferFrame.get(), input, 0);
	if (ret < 0) {
		logFfmpegError(LOG_WARNING, "hardware frame transfer to CPU failed", ret);
		av_frame_unref(m_cpuTransferFrame.get());
		m_hwTransferSwFormat = AV_PIX_FMT_NONE;
		m_hwTransferWidth = 0;
		m_hwTransferHeight = 0;
		return false;
	}

	copyColorMetadata(m_cpuTransferFrame.get(), input);
	output = m_cpuTransferFrame.get();
	return true;
}

SRT_FrameReceiver::SRT_FrameReceiver(const uint16_t port, std::string streamID,
				     std::map<AVCodecID, const AVCodec *> codecs, std::string host,
				     const Transport transport)
	: m_streamID(std::move(streamID)),
	  m_host(std::move(host)),
	  m_codecs(std::move(codecs)),
	  m_transport(transport),
	  m_port(port) {}

SRT_FrameReceiver::~SRT_FrameReceiver() {
	disconnectReceiver();
}

void SRT_FrameReceiver::connectReceiver(std::function<void(const obs_source_frame &)> &&frameCallback,
					std::function<void(const obs_source_audio &)> &&audioCallback,
					const bool forceSoftwareVideoDecoder) {
	std::lock_guard<std::mutex> lock(m_mutex);

	if (m_active.load() || m_frameReceiverThread.joinable()) {
		m_active.store(false);
		stopReceiver();
	}

	m_frameCallback = std::move(frameCallback);
	m_audioCallback = std::move(audioCallback);

	m_forceSoftwareVideoDecoder = forceSoftwareVideoDecoder;
	m_workerStage.store("starting", std::memory_order_relaxed);
	m_interruptStop.store(false);
	m_active.store(true);
	m_frameReceiverThread = std::jthread([this](const std::stop_token &token) {
		receiveThread(token);
		// Release decoder surfaces and the last device reference on their owning thread.
		closeStream();
		m_workerStage.store("releasing hardware devices", std::memory_order_relaxed);
		releaseHardwareDeviceCache();
	});
}

void SRT_FrameReceiver::disconnectReceiver() {
	std::lock_guard<std::mutex> lock(m_mutex);

	m_active.store(false);
	stopReceiver();

	m_frameCallback = nullptr;
	m_audioCallback = nullptr;
}

bool SRT_FrameReceiver::active() {
	return getBitrate() != 0;
}

uint32_t SRT_FrameReceiver::getBitrate() {
	constexpr uint64_t steadyWindowNs = 500000000ULL;
	constexpr uint64_t initialWindowNs = 100000000ULL;
	const uint64_t now = os_gettime_ns();
	const uint64_t last = m_bitrateLastCheck.load();
	const uint64_t windowNs = (m_lastBitrate.load() == 0 && m_videoDecoded.load() && m_bitCount.load() > 0)
					  ? initialWindowNs
					  : steadyWindowNs;
	if (last != 0 && now - last < windowNs) {
		return m_lastBitrate.load();
	}

	uint64_t expected = last;
	if (!m_bitrateLastCheck.compare_exchange_strong(expected, now)) {
		return m_lastBitrate.load();
	}

	const uint64_t byteCount = m_bitCount.exchange(0);
	const uint64_t elapsedNs = now - last;
	if (elapsedNs == 0) {
		m_bitCount.fetch_add(byteCount);
		return m_lastBitrate.load();
	}

	const uint32_t bitrate = static_cast<uint32_t>((byteCount * 8 * 1000000000ULL) / elapsedNs);
	// This runs on the stats reader, so it can still report a stuck receiver thread.
	const uint32_t previous = m_lastBitrate.exchange(bitrate);
	if (previous != 0 && bitrate == 0 && m_videoDecoded.load() && !m_interruptStop.load()) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: bitrate dropped to zero on port %u while %s",
			m_port, m_workerStage.load(std::memory_order_relaxed));
	}
	return bitrate;
}

int SRT_FrameReceiver::videoCodec() const {
	return m_videoCodecId.load(std::memory_order_relaxed);
}

void SRT_FrameReceiver::stopReceiver() {
	m_interruptStop.store(true);
	m_frameReceiverThread.request_stop();
	m_retryCv.notify_all();

	if (m_frameReceiverThread.joinable()) {
		obs_log(LOG_INFO, "SRT_FrameReceiver: stopping on port %u while %s", m_port,
			m_workerStage.load(std::memory_order_relaxed));
		m_frameReceiverThread.join();
		obs_log(LOG_INFO, "SRT_FrameReceiver: stopped");
	}
}

void SRT_FrameReceiver::closeStream() {
	m_workerStage.store("closing stream", std::memory_order_relaxed);
	m_cpuTransferFrame.reset();
	m_avCodecContext.reset();
	resetHardwareDecoder();
	m_avFormatContext.reset();
	m_avAudioCodecContext.reset();
	m_swsContext.reset();
	m_scaledBuffer.reset();
	m_swrContext.reset();
	m_convertedAudio.reset();
	av_channel_layout_uninit(&m_swrSrcLayout);
	m_swrSrcFormat = AV_SAMPLE_FMT_NONE;
	m_swrSrcRate = 0;
	m_swrSrcChannels = 0;
	m_videoStreamIdx = -1;
	m_audioStreamIdx = -1;
	m_audioDecoderFailed = false;
	m_discoveredStreamCount = 0;
	m_sharedClock.reset();
	m_videoFallbackClock.reset();
	m_audioFallbackClock.reset();
	m_lastVideoObsTs = 0;
	m_lastAudioObsTs = 0;
	m_lastVideoPtsNs = AV_NOPTS_VALUE;
	m_estimatedVideoFrameNs = 33333333ULL;
	m_consecutiveVideoErrors = 0;
	m_videoFlushesSinceFrame = 0;
	m_videoReopensSinceFrame = 0;
	m_lastVideoErrorLogNs = 0;
	m_lastAudioErrorLogNs = 0;
	m_lastCorruptLogNs = 0;
	m_lastCatchUpLogNs = 0;
	m_videoDecoded.store(false);
	m_videoCodecId.store(AV_CODEC_ID_NONE, std::memory_order_relaxed);
}

void SRT_FrameReceiver::receiveThread(const std::stop_token &token) {
	os_set_thread_name("quickirl-srt-rx");

	const AVPacketPtr packet(av_packet_alloc());
	const AVFramePtr frame(av_frame_alloc());

	if (!packet || !frame) {
		obs_log(LOG_ERROR, "SRT_FrameReceiver: failed to allocate FFmpeg packet/frame");
		m_active.store(false);
		return;
	}

	m_bitCount.store(0);
	m_lastBitrate.store(0);
	m_videoDecoded.store(false);
	m_bitrateLastCheck.store(os_gettime_ns());

	std::chrono::milliseconds retryDelay = c_reconnectRetryMin;
	bool readSinceOpen = false;
	bool videoDecodedSinceOpen = false;

	const auto waitBeforeRetry = [this, &token, &retryDelay]() {
		std::unique_lock<std::mutex> retryLock(m_retryMutex);
		m_retryCv.wait_for(retryLock, token, retryDelay, [&token]() { return token.stop_requested(); });
		retryDelay = std::min(retryDelay * 2, c_reconnectRetryMax);
	};

	while (!token.stop_requested()) {
		if (!m_avFormatContext) {
			closeStream();
			m_workerStage.store("opening stream", std::memory_order_relaxed);
			const std::chrono::steady_clock::time_point attemptStart = std::chrono::steady_clock::now();
			if (!openStream()) {
				if (std::chrono::steady_clock::now() - attemptStart >= c_reconnectRetryMax) {
					retryDelay = c_reconnectRetryMin;
				}
				waitBeforeRetry();
				continue;
			}
			readSinceOpen = false;
			videoDecodedSinceOpen = false;
		}

		m_workerStage.store("reading packet", std::memory_order_relaxed);
		const int ret = av_read_frame(m_avFormatContext.get(), packet.get());
		if (token.stop_requested()) {
			break;
		}
		if (ret < 0) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: read error, reconnecting");
			flushVideoDecoder(frame.get(), token);
			flushAudioDecoder(frame.get(), token);
			closeStream();
			if (!readSinceOpen) {
				waitBeforeRetry();
			}
			continue;
		}

		if (!readSinceOpen) {
			readSinceOpen = true;
			retryDelay = c_reconnectRetryMin;
		}

		const bool streamsChanged = m_avFormatContext->nb_streams != m_discoveredStreamCount;
		if ((!m_avCodecContext || (streamsChanged && !m_avAudioCodecContext && !m_audioDecoderFailed)) &&
		    m_avFormatContext->nb_streams > 0) {
			if (!discoverDecoders()) {
				av_packet_unref(packet.get());
				closeStream();
				waitBeforeRetry();
				continue;
			}
		}

		if (packet->size > 0 && videoDecodedSinceOpen) {
			m_bitCount.fetch_add(static_cast<uint64_t>(packet->size));
		}

		if (packet->stream_index == m_videoStreamIdx && m_avCodecContext) {
			if ((packet->flags & AV_PKT_FLAG_CORRUPT) != 0) {
				const uint64_t nowNs = os_gettime_ns();
				if (m_lastCorruptLogNs == 0 || nowNs - m_lastCorruptLogNs >= 2000000000ULL) {
					m_lastCorruptLogNs = nowNs;
					obs_log(LOG_WARNING,
						"SRT_FrameReceiver: dropping corrupt video packet during network loss");
				}
				av_packet_unref(packet.get());
				continue;
			}

			bool reconnectWithSoftwareDecoder = false;
			int receiveErrors = 0;
			int lastReceiveError = 0;
			m_workerStage.store("sending video packet", std::memory_order_relaxed);
			int sendRet = avcodec_send_packet(m_avCodecContext.get(), packet.get());
			if (sendRet == AVERROR(EAGAIN)) {
				// Decoder output buffer is full: drain frames first, then retry sending this packet.
				drainVideoFrames(frame.get(), videoDecodedSinceOpen, packet->size,
						 reconnectWithSoftwareDecoder, receiveErrors, lastReceiveError);
				if (!reconnectWithSoftwareDecoder && !token.stop_requested()) {
					m_workerStage.store("retrying video packet", std::memory_order_relaxed);
					sendRet = avcodec_send_packet(m_avCodecContext.get(), packet.get());
				}
			}

			if (!reconnectWithSoftwareDecoder) {
				// Always drain after send (even on send errors like VideoToolbox -12909) so buffered
				// frames cannot wedge the decoder into permanent AVERROR(EAGAIN).
				drainVideoFrames(frame.get(), videoDecodedSinceOpen, packet->size,
						 reconnectWithSoftwareDecoder, receiveErrors, lastReceiveError);
			}

			if (token.stop_requested()) {
				break;
			}

			if (!reconnectWithSoftwareDecoder && (sendRet < 0 || receiveErrors > 0)) {
				m_workerStage.store("recovering video decoder", std::memory_order_relaxed);
				if (sendRet < 0) {
					logRateLimitedDecodeError("sending video packet to decoder failed", sendRet,
								  m_lastVideoErrorLogNs);
				}

				const int effectiveError = sendRet < 0 ? sendRet : lastReceiveError;
				if (!recoverVideoDecoder(effectiveError, reconnectWithSoftwareDecoder)) {
					av_packet_unref(packet.get());
					closeStream();
					waitBeforeRetry();
					continue;
				}
			}

			if (reconnectWithSoftwareDecoder && !token.stop_requested()) {
				m_workerStage.store("switching to software decoding", std::memory_order_relaxed);
				obs_log(LOG_WARNING,
					"SRT_FrameReceiver: hardware decoding failed; switching to software decoding");
				m_avCodecContext.reset();
				if (m_avFormatContext && m_videoStreamIdx >= 0 &&
				    m_videoStreamIdx < static_cast<int>(m_avFormatContext->nb_streams) &&
				    openVideoDecoder(m_avFormatContext->streams[m_videoStreamIdx]->codecpar)) {
					m_consecutiveVideoErrors = 0;
					m_videoFlushesSinceFrame = 0;
					m_videoReopensSinceFrame = 0;
				} else {
					av_packet_unref(packet.get());
					closeStream();
					continue;
				}
			}

		} else if (packet->stream_index == m_audioStreamIdx && m_avAudioCodecContext) {
			if ((packet->flags & AV_PKT_FLAG_CORRUPT) != 0) {
				av_packet_unref(packet.get());
				continue;
			}

			m_workerStage.store("decoding audio", std::memory_order_relaxed);
			int sendRet = avcodec_send_packet(m_avAudioCodecContext.get(), packet.get());
			if (sendRet == AVERROR(EAGAIN)) {
				drainAudioFrames(frame.get());
				if (token.stop_requested()) {
					break;
				}
				m_workerStage.store("retrying audio packet", std::memory_order_relaxed);
				sendRet = avcodec_send_packet(m_avAudioCodecContext.get(), packet.get());
			}

			drainAudioFrames(frame.get());

			if (sendRet < 0) {
				logRateLimitedDecodeError("sending audio packet to decoder failed", sendRet,
							  m_lastAudioErrorLogNs);
				if (sendRet == AVERROR(EAGAIN) || sendRet == AVERROR_EXTERNAL) {
					avcodec_flush_buffers(m_avAudioCodecContext.get());
				}
			}
		}

		av_packet_unref(packet.get());
	}
}

void SRT_FrameReceiver::logRateLimitedDecodeError(const char *action, const int errorCode, uint64_t &lastLogNs) {
	const uint64_t nowNs = os_gettime_ns();
	if (lastLogNs == 0 || nowNs - lastLogNs >= 2000000000ULL) {
		lastLogNs = nowNs;
		logFfmpegError(LOG_WARNING, action, errorCode);
	}
}

void SRT_FrameReceiver::drainVideoFrames(AVFrame *frame, bool &videoDecodedSinceOpen, const int packetSize,
					 bool &reconnectWithSoftwareDecoder, int &receiveErrors,
					 int &lastReceiveError) {
	while (!m_interruptStop.load()) {
		m_workerStage.store("receiving video frame", std::memory_order_relaxed);
		const int receiveRet = avcodec_receive_frame(m_avCodecContext.get(), frame);
		if (receiveRet == AVERROR(EAGAIN) || receiveRet == AVERROR_EOF) {
			break;
		}

		if (receiveRet < 0) {
			++receiveErrors;
			lastReceiveError = receiveRet;
			logRateLimitedDecodeError("receiving video frame from decoder failed", receiveRet,
						  m_lastVideoErrorLogNs);
			break;
		}

		m_consecutiveVideoErrors = 0;
		m_videoFlushesSinceFrame = 0;
		m_videoReopensSinceFrame = 0;

		if (!videoDecodedSinceOpen) {
			videoDecodedSinceOpen = true;
			// Anchor the first bitrate window at the first visible frame so pre-IDR
			// wait time does not dilute the initial bitrate reported to the switcher.
			m_bitCount.store(packetSize > 0 ? static_cast<uint64_t>(packetSize) : 0ULL);
			m_bitrateLastCheck.store(os_gettime_ns());
			m_videoDecoded.store(true);
		}

		const bool wasSoftwareForced = m_forceSoftwareVideoDecoder;
		submitFrame(frame);
		av_frame_unref(frame);

		// The preference persists across packets. Reopen only on the transition to software.
		if (!wasSoftwareForced && m_forceSoftwareVideoDecoder) {
			reconnectWithSoftwareDecoder = true;
			break;
		}
	}
}

void SRT_FrameReceiver::drainAudioFrames(AVFrame *frame) {
	while (!m_interruptStop.load()) {
		m_workerStage.store("receiving audio frame", std::memory_order_relaxed);
		const int receiveRet = avcodec_receive_frame(m_avAudioCodecContext.get(), frame);
		if (receiveRet == AVERROR(EAGAIN) || receiveRet == AVERROR_EOF) {
			break;
		}

		if (receiveRet < 0) {
			logRateLimitedDecodeError("receiving audio frame from decoder failed", receiveRet,
						  m_lastAudioErrorLogNs);
			break;
		}

		submitAudio(frame);
		av_frame_unref(frame);
	}
}

bool SRT_FrameReceiver::recoverVideoDecoder(const int lastError, bool &reconnectWithSoftwareDecoder) {
	// Normal bitstream/reference-frame errors while waiting for the next keyframe after
	// packet loss do not indicate a wedged decoder and must not disable hardware decoding.
	if (lastError == AVERROR_INVALIDDATA) {
		return true;
	}

	++m_consecutiveVideoErrors;

	const bool immediateReset = (lastError == AVERROR_EXTERNAL || lastError == AVERROR(EAGAIN));
	if (!immediateReset && m_consecutiveVideoErrors < 3) {
		return true;
	}

	if (m_videoFlushesSinceFrame < 2) {
		obs_log(LOG_INFO, "SRT_FrameReceiver: flushing video decoder to recover from stream error");
		avcodec_flush_buffers(m_avCodecContext.get());
		++m_videoFlushesSinceFrame;
		m_consecutiveVideoErrors = 0;
		return true;
	}

	if (m_videoReopensSinceFrame < 2 && m_avFormatContext && m_videoStreamIdx >= 0 &&
	    m_videoStreamIdx < static_cast<int>(m_avFormatContext->nb_streams)) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: recreating video decoder in-place after persistent errors");
		m_avCodecContext.reset();
		if (openVideoDecoder(m_avFormatContext->streams[m_videoStreamIdx]->codecpar)) {
			++m_videoReopensSinceFrame;
			m_videoFlushesSinceFrame = 0;
			m_consecutiveVideoErrors = 0;
			return true;
		}
		return false;
	}

	if (m_usingHardwareDecoder && !m_forceSoftwareVideoDecoder) {
		m_forceSoftwareVideoDecoder = true;
		reconnectWithSoftwareDecoder = true;
		return true;
	}

	m_consecutiveVideoErrors = 0;
	m_videoFlushesSinceFrame = 0;
	return true;
}

std::optional<uint64_t> SRT_FrameReceiver::computePresentationTimestamp(const AVFrame *frame, const int streamIdx,
									const bool isVideo) {
	constexpr int64_t c_maxClockDriftNs = 1500000000LL;
	constexpr uint64_t c_audioLeadNs = 45000000ULL;
	constexpr int64_t c_lagToleranceNs = 20000000LL;
	constexpr int64_t c_maxBurstAheadNs = 140000000LL;
	constexpr uint64_t c_minVideoStepNs = 5000000ULL;
	constexpr uint64_t c_maxVideoStepNs = 80000000ULL;
	constexpr uint64_t c_obsResetJumpNs = 2100000000ULL;
	constexpr uint64_t c_backwardsResetNs = 500000000ULL;
	const uint64_t nowNs = os_gettime_ns();
	const uint64_t defaultObsNs = nowNs + c_audioLeadNs;

	if (!frame || !m_avFormatContext || streamIdx < 0 ||
	    streamIdx >= static_cast<int>(m_avFormatContext->nb_streams)) {
		return defaultObsNs;
	}

	const AVStream *const stream = m_avFormatContext->streams[streamIdx];
	const int64_t rawPts = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp
									      : frame->pts;
	if (!stream || rawPts == AV_NOPTS_VALUE || stream->time_base.num <= 0 || stream->time_base.den <= 0) {
		return defaultObsNs;
	}

	const int64_t ptsNs = av_rescale_q(rawPts, stream->time_base, AVRational{1, 1000000000});
	StreamClock &trackClock = isVideo ? m_videoFallbackClock : m_audioFallbackClock;
	StreamClock *activeClock = &m_sharedClock;
	int64_t candidate = static_cast<int64_t>(nowNs);

	if (!m_sharedClock.anchored) {
		m_sharedClock.anchored = true;
		m_sharedClock.anchorPtsNs = ptsNs;
		m_sharedClock.anchorSysNs = nowNs;
		trackClock.reset();
	} else {
		const int64_t sharedCandidate =
			static_cast<int64_t>(m_sharedClock.anchorSysNs) + (ptsNs - m_sharedClock.anchorPtsNs);
		if (std::llabs(sharedCandidate - static_cast<int64_t>(nowNs)) <= c_maxClockDriftNs &&
		    sharedCandidate > 0) {
			candidate = sharedCandidate;
			trackClock.reset();
		} else {
			// Either this track uses a different PTS epoch or a >1.5s discontinuity occurred.
			activeClock = &trackClock;
			if (!trackClock.anchored) {
				trackClock.anchored = true;
				trackClock.anchorPtsNs = ptsNs;
				trackClock.anchorSysNs = nowNs;
				candidate = static_cast<int64_t>(nowNs);
			} else {
				const int64_t trackCandidate =
					static_cast<int64_t>(trackClock.anchorSysNs) + (ptsNs - trackClock.anchorPtsNs);
				if (std::llabs(trackCandidate - static_cast<int64_t>(nowNs)) <= c_maxClockDriftNs &&
				    trackCandidate > 0) {
					candidate = trackCandidate;
				} else {
					trackClock.anchorPtsNs = ptsNs;
					trackClock.anchorSysNs = nowNs;
					m_sharedClock.anchored = true;
					m_sharedClock.anchorPtsNs = ptsNs;
					m_sharedClock.anchorSysNs = nowNs;
					activeClock = &m_sharedClock;
					candidate = static_cast<int64_t>(nowNs);
				}
			}
		}
	}

	// Keep the live clock pinned to wall time:
	// 1. If packets arrived late (TCP stall / cellular dip), advance the anchor so audio timestamps
	//    never fall behind OBS's mixer clock and ratchet up permanent global audio buffering.
	// 2. If packets arrive faster than real time (draining a TCP backlog), pull the anchor back and
	//    skip excess stale frames so playback snaps back to the live edge.
	const int64_t nowSigned = static_cast<int64_t>(nowNs);
	if (candidate < nowSigned - c_lagToleranceNs) {
		activeClock->anchorPtsNs = ptsNs;
		activeClock->anchorSysNs = nowNs;
		candidate = nowSigned;
	} else if (candidate > nowSigned + c_maxBurstAheadNs) {
		activeClock->anchorPtsNs = ptsNs;
		activeClock->anchorSysNs = nowNs + static_cast<uint64_t>(c_maxBurstAheadNs);
		candidate = nowSigned + c_maxBurstAheadNs;

		if (!isVideo || m_lastVideoObsTs != 0) {
			if (m_lastCatchUpLogNs == 0 || nowNs - m_lastCatchUpLogNs >= 5000000000ULL) {
				m_lastCatchUpLogNs = nowNs;
				obs_log(LOG_INFO,
					"SRT_FrameReceiver: skipping stale buffered frames to stay at live edge");
			}
			return std::nullopt;
		}
	}

	const uint64_t desiredNs = static_cast<uint64_t>(candidate) + c_audioLeadNs;

	if (!isVideo) {
		uint64_t mappedNs = desiredNs;
		if (m_lastAudioObsTs != 0 && mappedNs <= m_lastAudioObsTs) {
			if (m_lastAudioObsTs - mappedNs > c_backwardsResetNs) {
				mappedNs = defaultObsNs;
			} else if (frame->sample_rate > 0 && frame->nb_samples > 0) {
				const uint64_t frameDurNs = static_cast<uint64_t>(
					av_rescale_q(frame->nb_samples, AVRational{1, frame->sample_rate},
						     AVRational{1, 1000000000}));
				mappedNs = m_lastAudioObsTs + std::max<uint64_t>(frameDurNs, 1ULL);
			} else {
				mappedNs = m_lastAudioObsTs + 1;
			}
		}

		m_lastAudioObsTs = mappedNs;
		return mappedNs;
	}

	uint64_t mappedNs = desiredNs;
	if (m_lastVideoObsTs != 0) {
		if (m_lastVideoPtsNs != AV_NOPTS_VALUE && ptsNs > m_lastVideoPtsNs) {
			const uint64_t ptsStepNs = static_cast<uint64_t>(ptsNs - m_lastVideoPtsNs);
			if (ptsStepNs >= c_minVideoStepNs && ptsStepNs <= c_maxVideoStepNs) {
				m_estimatedVideoFrameNs = ptsStepNs;
			}
		}

		if (desiredNs > m_lastVideoObsTs) {
			const uint64_t jumpNs = desiredNs - m_lastVideoObsTs;
			if (jumpNs > c_maxVideoStepNs && jumpNs <= c_obsResetJumpNs) {
				// libobs freezes source->last_frame_ts while async_frames is empty during a stall.
				// Slew forward at c_maxVideoStepNs per frame so the gap converges back to audio
				// within a few frames without triggering a single large jump that stalls OBS.
				mappedNs = m_lastVideoObsTs + std::min(jumpNs, c_maxVideoStepNs);
			}
		} else if (m_lastVideoObsTs - desiredNs > c_backwardsResetNs) {
			mappedNs = defaultObsNs;
		} else {
			mappedNs = m_lastVideoObsTs + 1;
		}
	}

	m_lastVideoObsTs = mappedNs;
	m_lastVideoPtsNs = ptsNs;
	return mappedNs;
}

void SRT_FrameReceiver::flushVideoDecoder(AVFrame *frame, const std::stop_token &token) {
	if (!m_avCodecContext || !frame) {
		return;
	}

	const int sendRet = avcodec_send_packet(m_avCodecContext.get(), nullptr);
	if (sendRet < 0 && sendRet != AVERROR_EOF) {
		logFfmpegError(LOG_WARNING, "flushing video decoder failed", sendRet);
		return;
	}

	while (!token.stop_requested()) {
		const int receiveRet = avcodec_receive_frame(m_avCodecContext.get(), frame);
		if (receiveRet == AVERROR(EAGAIN) || receiveRet == AVERROR_EOF) {
			break;
		}

		if (receiveRet < 0) {
			logFfmpegError(LOG_WARNING, "receiving flushed video frame failed", receiveRet);
			break;
		}

		submitFrame(frame);
		av_frame_unref(frame);
	}
}

void SRT_FrameReceiver::flushAudioDecoder(AVFrame *frame, const std::stop_token &token) {
	if (!m_avAudioCodecContext || !frame) {
		return;
	}

	const int sendRet = avcodec_send_packet(m_avAudioCodecContext.get(), nullptr);
	if (sendRet < 0 && sendRet != AVERROR_EOF) {
		logFfmpegError(LOG_WARNING, "flushing audio decoder failed", sendRet);
		return;
	}

	while (!token.stop_requested()) {
		const int receiveRet = avcodec_receive_frame(m_avAudioCodecContext.get(), frame);
		if (receiveRet == AVERROR(EAGAIN) || receiveRet == AVERROR_EOF) {
			break;
		}

		if (receiveRet < 0) {
			logFfmpegError(LOG_WARNING, "receiving flushed audio frame failed", receiveRet);
			break;
		}

		submitAudio(frame);
		av_frame_unref(frame);
	}
}

bool SRT_FrameReceiver::openVideoDecoder(const AVCodecParameters *parameters) {
	const auto selectedCodecIt = m_codecs.find(parameters->codec_id);
	if (selectedCodecIt == m_codecs.end() || selectedCodecIt->second == nullptr) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: unsupported video codec id %d", parameters->codec_id);
		return false;
	}

	auto createContext = [this, parameters](const AVCodec *codec, const bool enableHardware) -> AVCodecContextPtr {
		AVCodecContextPtr codecContext(avcodec_alloc_context3(codec));
		if (!codecContext) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: avcodec_alloc_context3 failed");
			return {};
		}

		const int parametersRet = avcodec_parameters_to_context(codecContext.get(), parameters);
		if (parametersRet < 0) {
			logFfmpegError(LOG_WARNING, "copying video codec parameters failed", parametersRet);
			return {};
		}

		codecContext->max_pixels = c_maxPixels;
		// Slice threading avoids multi-frame pipeline buffering without breaking DPB reordering.
		codecContext->thread_type = FF_THREAD_SLICE;
		if (enableHardware) {
			(void)configureHardwareDecoder(codecContext.get(), codec);
		} else {
			resetHardwareDecoder();
		}

		const int openRet = avcodec_open2(codecContext.get(), codec, nullptr);
		if (openRet < 0) {
			logFfmpegError(LOG_WARNING, "opening video decoder failed", openRet);
			codecContext.reset();
			resetHardwareDecoder();
			return {};
		}

		return codecContext;
	};

	const AVCodec *codec = selectedCodecIt->second;
	AVCodecContextPtr codecContext;
	if (!m_forceSoftwareVideoDecoder) {
		codecContext = createContext(codec, true);
	}

	if (!codecContext) {
		const AVCodec *softwareCodec = findSoftwareDecoder(parameters->codec_id);
		if (!softwareCodec) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: no software fallback for video codec id %d",
				parameters->codec_id);
			return false;
		}

		if (softwareCodec != codec) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: falling back from decoder %s to %s", codec->name,
				softwareCodec->name);
			codec = softwareCodec;
			if (!m_forceSoftwareVideoDecoder) {
				codecContext = createContext(codec, true);
			}
		} else {
			codec = softwareCodec;
		}

		if (!codecContext) {
			codecContext = createContext(codec, false);
		}
		if (!codecContext) {
			return false;
		}
	}

	m_avCodecContext = std::move(codecContext);
	m_videoCodecId.store(parameters->codec_id, std::memory_order_relaxed);
	obs_log(LOG_INFO, "SRT_FrameReceiver: connected, video codec: %s (%dx%d)%s", codec->name, parameters->width,
		parameters->height, m_usingHardwareDecoder ? " with hardware acceleration" : "");
	return true;
}

bool SRT_FrameReceiver::openAudioDecoder(const AVCodecParameters *parameters) {
	if (!audioCodecAllowed(parameters->codec_id)) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: rejected audio codec id %d", parameters->codec_id);
		return false;
	}

	const std::map<AVCodecID, const AVCodec *>::const_iterator selectedCodecIt =
		m_codecs.find(parameters->codec_id);
	if (selectedCodecIt == m_codecs.end() || selectedCodecIt->second == nullptr) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: unsupported audio codec id %d", parameters->codec_id);
		return false;
	}

	const AVCodec *codec = selectedCodecIt->second;
	AVCodecContextPtr codecContext(avcodec_alloc_context3(codec));
	if (!codecContext) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: avcodec_alloc_context3 failed");
		return false;
	}

	if (avcodec_parameters_to_context(codecContext.get(), parameters) < 0) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: avcodec_parameters_to_context failed");
		return false;
	}

	codecContext->max_pixels = c_maxPixels;

	if (avcodec_open2(codecContext.get(), codec, nullptr) < 0) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: failed to open audio decoder %s", codec->name);
		return false;
	}

	m_avAudioCodecContext = std::move(codecContext);
	return true;
}

bool SRT_FrameReceiver::discoverDecoders() {
	if (!m_avFormatContext) {
		return false;
	}

	for (unsigned int i = 0; i < m_avFormatContext->nb_streams; ++i) {
		const AVCodecParameters *par = m_avFormatContext->streams[i]->codecpar;
		if (!par || par->codec_id == AV_CODEC_ID_NONE) {
			continue;
		}

		if (m_videoStreamIdx == -1 && par->codec_type == AVMEDIA_TYPE_VIDEO) {
			if (!codecAllowed(par->codec_id)) {
				obs_log(LOG_WARNING, "SRT_FrameReceiver: rejected codec id %d", par->codec_id);
				return false;
			}

			if (par->width > 0 && par->height > 0 && !geometryAllowed(par->width, par->height)) {
				obs_log(LOG_WARNING, "SRT_FrameReceiver: rejected stream geometry %dx%d", par->width,
					par->height);
				return false;
			}

			if (!openVideoDecoder(par)) {
				return false;
			}

			m_videoStreamIdx = static_cast<int>(i);
			continue;
		}

		if (m_audioStreamIdx == -1 && !m_audioDecoderFailed && par->codec_type == AVMEDIA_TYPE_AUDIO) {
			if (openAudioDecoder(par)) {
				m_audioStreamIdx = static_cast<int>(i);
			} else {
				m_audioDecoderFailed = true;
			}
		}
	}

	m_discoveredStreamCount = m_avFormatContext->nb_streams;
	return true;
}

bool SRT_FrameReceiver::openStream() {
	AVFormatContext *avFormatContext = avformat_alloc_context();
	if (!avFormatContext) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: avformat_alloc_context failed");
		return false;
	}

	avFormatContext->interrupt_callback.callback = ffmpegInterruptCallback;
	avFormatContext->interrupt_callback.opaque = &m_interruptStop;
	avFormatContext->flags |= AVFMT_FLAG_NOBUFFER;

	const std::string &whitelist = decoderWhitelist();
	avFormatContext->codec_whitelist = av_strdup(whitelist.c_str());
	if (!avFormatContext->codec_whitelist) {
		avformat_free_context(avFormatContext);
		return false;
	}

	const std::string host = (m_host.find(':') != std::string::npos && (m_host.empty() || m_host.front() != '['))
					 ? std::format("[{}]", m_host)
					 : m_host;
	const AVInputFormat *inputFormat = nullptr;
	AVDictionary *options = nullptr;
	std::string url;

	if (m_transport == Transport::RTSP) {
		av_dict_set(&options, "rtsp_transport", "tcp", 0);
		av_dict_set(&options, "tcp_nodelay", "1", 0);
		av_dict_set(&options, "timeout", "20000000", 0);
		av_dict_set(&options, "max_delay", "0", 0);
		av_dict_set(&options, "fpsprobesize", "0", 0);
		url = std::format("rtsp://{}:{}/{}", host, m_port, m_streamID);
	} else {
		// SRT from MediaMTX and go-irl always carries MPEG-TS; specifying the format skips
		// container probing and lets PAT/PMT open decoders without waiting for find_stream_info.
		// Do not set rw_timeout on SRT: libsrt already detects dead peers via its built-in
		// keepalive (peeridleto, 5s) and interrupt_callback wakes blocked reads within ~100ms,
		// whereas rw_timeout causes an idle go-irl downstream socket to time out every 60s and
		// spam mpegts packet-size warnings + reconnects.
		inputFormat = av_find_input_format("mpegts");
		const char *const srtLatencyUs = isLoopbackHost(m_host) ? "20000" : "250000";
		av_dict_set(&options, "mode", "caller", 0);
		av_dict_set(&options, "connect_timeout", "5000", 0);
		av_dict_set(&options, "transtype", "live", 0);
		av_dict_set(&options, "latency", srtLatencyUs, 0);
		av_dict_set(&options, "rcvlatency", srtLatencyUs, 0);
		av_dict_set(&options, "peerlatency", srtLatencyUs, 0);
		av_dict_set(&options, "probesize", "8388608", 0);
		av_dict_set(&options, "analyzeduration", "0", 0);
		av_dict_set(&options, "fpsprobesize", "0", 0);
		av_dict_set(&options, "streamid", m_streamID.c_str(), 0);
		url = std::format("srt://{}:{}", host, m_port);
	}

	const int ret = avformat_open_input(&avFormatContext, url.c_str(), inputFormat, &options);
	av_dict_free(&options);

	if (ret < 0) {
		logFfmpegError(LOG_WARNING, "avformat_open_input failed", ret);
		return false;
	}

	AVFormatContextPtr formatContext(avFormatContext);
	if (m_interruptStop.load()) {
		return false;
	}

	// RTSP SDP provides complete stream descriptors up front; SRT MPEG-TS populates streams
	// either during open_input (from PAT/PMT) or lazily as packets arrive in receiveThread().
	if (m_transport == Transport::RTSP && formatContext->nb_streams == 0) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: RTSP stream has no tracks");
		return false;
	}

	m_avFormatContext = std::move(formatContext);
	if (!discoverDecoders()) {
		closeStream();
		return false;
	}

	if (m_transport == Transport::RTSP && m_videoStreamIdx < 0) {
		// Rare fallback if SDP lacked a video codec descriptor (e.g. unusual pulled stream).
		m_avFormatContext->max_analyze_duration = 500000;
		if (avformat_find_stream_info(m_avFormatContext.get(), nullptr) < 0 || !discoverDecoders() ||
		    m_videoStreamIdx < 0) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: no video stream found in RTSP payload");
			closeStream();
			return false;
		}
	}

	return true;
}

void SRT_FrameReceiver::submitFrame(AVFrame *frame) {
	if (!geometryAllowed(frame->width, frame->height)) {
		return;
	}

	if (!m_active.load() || !m_frameCallback) {
		return;
	}

	const std::optional<uint64_t> timestamp = computePresentationTimestamp(frame, m_videoStreamIdx, true);
	if (!timestamp.has_value()) {
		return;
	}

	m_workerStage.store("transferring video frame", std::memory_order_relaxed);
	AVFrame *cpuFrame = nullptr;
	bool unmapAfterUse = false;
	if (!transferHardwareFrame(frame, cpuFrame, unmapAfterUse)) {
		m_forceSoftwareVideoDecoder = true;
		return;
	}

	struct MappedFrameGuard {
		AVFrame *mappedFrame = nullptr;
		~MappedFrameGuard() {
			if (mappedFrame) {
				av_frame_unref(mappedFrame);
			}
		}
	} unmapGuard{unmapAfterUse ? cpuFrame : nullptr};

	frame = cpuFrame;

	obs_source_frame obsFrame = {};
	obsFrame.width = frame->width;
	obsFrame.height = frame->height;
	obsFrame.timestamp = *timestamp;

	const auto srcFormat = static_cast<AVPixelFormat>(frame->format);
	const video_format directFmt = ffmpegToObsFormat(srcFormat);

	bool hasNegativeLinesize = false;
	for (int i = 0; i < MAX_AV_PLANES; i++) {
		if (frame->linesize[i] < 0) {
			hasNegativeLinesize = true;
			break;
		}
	}

	if (directFmt != VIDEO_FORMAT_NONE && !hasNegativeLinesize) {
		for (int i = 0; i < MAX_AV_PLANES; i++) {
			obsFrame.data[i] = frame->data[i];
			obsFrame.linesize[i] = static_cast<uint32_t>(frame->linesize[i]);
		}

		obsFrame.format = directFmt;
		setObsColorMetadata(obsFrame, frame);
		m_workerStage.store("outputting video to OBS", std::memory_order_relaxed);
		m_frameCallback(obsFrame);
		return;
	}

	const bool scalerStale = !m_swsContext || m_scaledBuffer.width != frame->width ||
				 m_scaledBuffer.height != frame->height || m_scaledBuffer.srcFormat != srcFormat;
	if (scalerStale) {
		m_swsContext.reset(sws_getContext(frame->width, frame->height, srcFormat, frame->width, frame->height,
						  AV_PIX_FMT_YUV420P, SWS_POINT, nullptr, nullptr, nullptr));
		if (!m_swsContext) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: sws_getContext failed");
			m_scaledBuffer.reset();
			return;
		}

		m_scaledBuffer.reset();
		if (av_image_alloc(m_scaledBuffer.data, m_scaledBuffer.lineSize, frame->width, frame->height,
				   AV_PIX_FMT_YUV420P, 32) < 0) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: av_image_alloc failed");
			m_swsContext.reset();
			return;
		}

		m_scaledBuffer.width = frame->width;
		m_scaledBuffer.height = frame->height;
		m_scaledBuffer.srcFormat = srcFormat;
	}

	if (!m_swsContext || !m_scaledBuffer.data[0]) {
		return;
	}

	if (sws_scale(m_swsContext.get(), frame->data, frame->linesize, 0, frame->height, m_scaledBuffer.data,
		      m_scaledBuffer.lineSize) < 1) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: sws_scale failed");
		return;
	}

	for (int i = 0; i < 3; i++) {
		obsFrame.data[i] = m_scaledBuffer.data[i];
		obsFrame.linesize[i] = static_cast<uint32_t>(m_scaledBuffer.lineSize[i]);
	}

	obsFrame.format = VIDEO_FORMAT_I420;
	setObsColorMetadata(obsFrame, frame);
	m_workerStage.store("outputting video to OBS", std::memory_order_relaxed);
	m_frameCallback(obsFrame);
}

void SRT_FrameReceiver::submitAudio(AVFrame *frame) {
	if (!m_active.load() || !m_audioCallback) {
		return;
	}

	const speaker_layout speakers = ffmpegToObsSpeakers(frame->ch_layout.nb_channels);
	if (speakers == SPEAKERS_UNKNOWN) {
		return;
	}

	const std::optional<uint64_t> timestamp = computePresentationTimestamp(frame, m_audioStreamIdx, false);
	if (!timestamp.has_value()) {
		return;
	}

	obs_source_audio obsAudio = {};
	obsAudio.speakers = speakers;
	obsAudio.timestamp = *timestamp;
	obsAudio.samples_per_sec = frame->sample_rate;

	const auto srcFormat = static_cast<AVSampleFormat>(frame->format);
	const audio_format directFmt = ffmpegToObsAudioFormat(srcFormat);

	if (directFmt != AUDIO_FORMAT_UNKNOWN) {
		obsAudio.frames = frame->nb_samples;
		obsAudio.format = directFmt;
		for (int i = 0; i < MAX_AV_PLANES; i++)
			obsAudio.data[i] = frame->data[i];
		m_workerStage.store("outputting audio to OBS", std::memory_order_relaxed);
		m_audioCallback(obsAudio);
		return;
	}

	const bool converterStale = !m_swrContext || m_swrSrcFormat != srcFormat ||
				    m_swrSrcRate != frame->sample_rate ||
				    m_swrSrcChannels != frame->ch_layout.nb_channels ||
				    av_channel_layout_compare(&m_swrSrcLayout, &frame->ch_layout) != 0;
	if (converterStale) {
		m_swrContext.reset();
		m_convertedAudio.reset();

		SwrContext *swr = nullptr;
		if (swr_alloc_set_opts2(&swr, &frame->ch_layout, AV_SAMPLE_FMT_FLTP, frame->sample_rate,
					&frame->ch_layout, srcFormat, frame->sample_rate, 0, nullptr) < 0 ||
		    swr_init(swr) < 0) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: swr_alloc_set_opts2/swr_init failed");
			swr_free(&swr);
			return;
		}

		m_swrContext.reset(swr);
		m_swrSrcFormat = srcFormat;
		m_swrSrcRate = frame->sample_rate;
		m_swrSrcChannels = frame->ch_layout.nb_channels;
		av_channel_layout_uninit(&m_swrSrcLayout);
		av_channel_layout_copy(&m_swrSrcLayout, &frame->ch_layout);
	}

	const int outCapacity = swr_get_out_samples(m_swrContext.get(), frame->nb_samples);
	if (outCapacity <= 0) {
		return;
	}

	if (m_convertedAudio.capacity < outCapacity || m_convertedAudio.channels != frame->ch_layout.nb_channels) {
		m_convertedAudio.reset();
		if (av_samples_alloc(m_convertedAudio.data, nullptr, frame->ch_layout.nb_channels, outCapacity,
				     AV_SAMPLE_FMT_FLTP, 0) < 0) {
			obs_log(LOG_WARNING, "SRT_FrameReceiver: av_samples_alloc failed");
			return;
		}

		m_convertedAudio.capacity = outCapacity;
		m_convertedAudio.channels = frame->ch_layout.nb_channels;
	}

	const int converted = swr_convert(m_swrContext.get(), m_convertedAudio.data, m_convertedAudio.capacity,
					  const_cast<const uint8_t **>(frame->extended_data), frame->nb_samples);
	if (converted <= 0) {
		obs_log(LOG_WARNING, "SRT_FrameReceiver: swr_convert failed");
		return;
	}

	obsAudio.frames = converted;
	obsAudio.format = AUDIO_FORMAT_FLOAT_PLANAR;
	for (int i = 0; i < MAX_AV_PLANES; i++) {
		obsAudio.data[i] = m_convertedAudio.data[i];
	}

	m_workerStage.store("outputting audio to OBS", std::memory_order_relaxed);
	m_audioCallback(obsAudio);
}
