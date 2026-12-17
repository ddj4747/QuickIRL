#pragma once

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

struct DecoderInfo {
	const AVCodec *codec;
	std::string name;
	std::string description;
};

class FFmpegCodecUtils final {
public:
	FFmpegCodecUtils() = delete;

	static std::vector<DecoderInfo> findDecoders(AVCodecID codecId);

private:
	static constexpr std::array<std::string_view, 65> c_preferredDecoders = {
		"h264_cuvid",
		"hevc_cuvid",
		"av1_cuvid",
		"vp9_cuvid",
		"vp8_cuvid",
		"mpeg4_cuvid",
		"mjpeg_cuvid",
		"h264_amf",
		"hevc_amf",
		"av1_amf",
		"vp9_amf",
		"vp8_amf",
		"mpeg4_amf",
		"mjpeg_amf",
		"h264_qsv",
		"hevc_qsv",
		"av1_qsv",
		"vp9_qsv",
		"vp8_qsv",
		"mpeg4_qsv",
		"mjpeg_qsv",
		"h264_rkmpp",
		"hevc_rkmpp",
		"av1_rkmpp",
		"vp9_rkmpp",
		"vp8_rkmpp",
		"mpeg4_rkmpp",
		"mjpeg_rkmpp",
		"h264_v4l2m2m",
		"hevc_v4l2m2m",
		"av1_v4l2m2m",
		"vp9_v4l2m2m",
		"vp8_v4l2m2m",
		"mpeg4_v4l2m2m",
		"mjpeg_v4l2m2m",
		"h264_mediacodec",
		"hevc_mediacodec",
		"av1_mediacodec",
		"vp9_mediacodec",
		"vp8_mediacodec",
		"mpeg4_mediacodec",
		"mjpeg_mediacodec",
		"h264_videotoolbox",
		"hevc_videotoolbox",
		"av1_videotoolbox",
		"vp9_videotoolbox",
		"h264_mmal",
		"mpeg4_mmal",
		"mjpeg_mmal",
		"libfdk_aac",
		"aac",
		"aac_fixed",
		"libopus",
		"opus",
		"mp3float",
		"mp3",
		"flac",
		"alac",
		"ac3",
		"ac3_fixed",
		"eac3",
		"libvorbis",
		"vorbis",
		"pcm_s16le",
		"pcm_s24le",
	};

	static std::size_t preferredDecoderRank(const DecoderInfo &decoder);
	static bool canOpenDecoder(const AVCodec *codec);
	static std::vector<DecoderInfo> collectDecoders(AVCodecID codecId);
};
