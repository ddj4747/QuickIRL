#include <FFmpegCodecUtils.h>

#include <algorithm>
#include <iterator>
#include <map>
#include <mutex>

std::size_t FFmpegCodecUtils::preferredDecoderRank(const DecoderInfo &decoder) {
	const auto position = std::ranges::find(c_preferredDecoders, decoder.name);
	if (position == c_preferredDecoders.end()) {
		return c_preferredDecoders.size();
	}

	return static_cast<std::size_t>(std::distance(c_preferredDecoders.begin(), position));
}

bool FFmpegCodecUtils::canOpenDecoder(const AVCodec *codec) {
	if (!codec) {
		return false;
	}

	if ((codec->capabilities & AV_CODEC_CAP_HARDWARE) == 0) {
		return true;
	}

	AVCodecContext *ctx = avcodec_alloc_context3(codec);
	if (!ctx) {
		return false;
	}

	const int ret = avcodec_open2(ctx, codec, nullptr);
	avcodec_free_context(&ctx);
	return ret == 0;
}

std::vector<DecoderInfo> FFmpegCodecUtils::collectDecoders(const AVCodecID codecId) {
	std::vector<DecoderInfo> result;

	void *iterator = nullptr;
	const AVCodec *codec = nullptr;

	while ((codec = av_codec_iterate(&iterator)) != nullptr) {
		if (!av_codec_is_decoder(codec) || codec->id != codecId ||
		    (codec->capabilities & AV_CODEC_CAP_EXPERIMENTAL) != 0) {
			continue;
		}

		if (!canOpenDecoder(codec)) {
			continue;
		}

		DecoderInfo info{
			.codec = codec,
			.name = codec->name ? codec->name : "",
			.description = codec->long_name ? codec->long_name : "",
		};

		result.push_back(std::move(info));
	}

	std::ranges::stable_sort(result, [](const DecoderInfo &left, const DecoderInfo &right) {
		return preferredDecoderRank(left) < preferredDecoderRank(right);
	});

	return result;
}

std::vector<DecoderInfo> FFmpegCodecUtils::findDecoders(const AVCodecID codecId) {
	static std::mutex cacheMutex;
	static std::map<AVCodecID, std::vector<DecoderInfo>> cache;

	std::lock_guard<std::mutex> lock(cacheMutex);
	if (const auto cached = cache.find(codecId); cached != cache.end()) {
		return cached->second;
	}

	// No av_log_set_level() here: it is process-global and races with OBS's own FFmpeg logging.
	std::vector<DecoderInfo> result = collectDecoders(codecId);

	cache.emplace(codecId, result);
	return result;
}
