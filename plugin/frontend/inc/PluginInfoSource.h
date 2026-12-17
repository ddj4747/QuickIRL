#pragma once

#include <obs-module.h>
#include <plugin-support.h>
#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#ifndef NO_DISCARD
#define NO_DISCARD [[nodiscard]]
#endif

class PluginInfoSource {
public:
	static void registerType();
	static PluginInfoSource *fromSource(obs_source_t *source);
	static const char *id();

	PluginInfoSource(const PluginInfoSource &) = delete;
	PluginInfoSource &operator=(const PluginInfoSource &) = delete;

private:
	enum class BitrateFormat { Auto, Bits, Kilobits, Megabits, Bytes, Kilobytes, Megabytes };

	PluginInfoSource(obs_data_t *settings, obs_source_t *source);
	~PluginInfoSource();

	static const char *OnGetName(void *type_data);
	static void *OnCreate(obs_data_t *settings, obs_source_t *source);
	static void OnDestroy(void *data);
	static uint32_t OnGetWidth(void *data);
	static uint32_t OnGetHeight(void *data);
	static obs_properties_t *OnGetProperties(void *data);
	static void OnGetDefaults(obs_data_t *settings);
	static void OnUpdate(void *data, obs_data_t *settings);
	static void OnVideoTick(void *data, float seconds);
	static void OnVideoRender(void *data, gs_effect_t *effect);

	static vec4 straightColor(uint32_t color, int opacity);
	static void readSettings(obs_data_t *settings, PluginInfoSource *source);
	static BitrateFormat bitrateFormatFromString(const char *value);
	static std::string formatBitrate(uint64_t bitsPerSecond, BitrateFormat format);
	static void setOutlineFieldsVisible(obs_properties_t *props, bool outline);
	static bool onOutlineChanged(obs_properties_t *props, obs_property_t *property, obs_data_t *settings);
	static void setIconOutlineFieldsVisible(obs_properties_t *props, bool outline);
	static bool onIconOutlineChanged(obs_properties_t *props, obs_property_t *property, obs_data_t *settings);
	static void setFontDefaults(obs_data_t *settings);
	static int qualityBars(uint64_t bitsPerSecond, uint32_t width, uint32_t height, int codecId);
	static double codecBitrateFactor(int codecId);

	struct IconPlacement {
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t gap = 0;
		uint32_t offsetY = 0;
	};

	struct CachedIconTexture {
		gs_texture_t *texture = nullptr;
		uint32_t maskWidth = 0;
		uint32_t textureWidth = 0;
		uint32_t textureHeight = 0;
	};

	static constexpr size_t kQualityLevelCount = 5;
	static constexpr int kMaxQualityLevel = static_cast<int>(kQualityLevelCount) - 1;
	static constexpr uint32_t kIconPadding = 96;
	static constexpr float kStatsPollIntervalSec = 0.2f;
	static constexpr int kMinOpacity = 0;
	static constexpr int kMaxOpacity = 100;
	static constexpr float kMaxColorChannel = 255.0f;
	static constexpr uint32_t kColorChannelMask = 0xFFu;
	static constexpr unsigned int kGreenChannelShift = 8;
	static constexpr unsigned int kBlueChannelShift = 16;
	static constexpr uint32_t kDefaultColor = 0xFFFFFF;
	static constexpr int kDefaultFontSize = 48;
	static constexpr int kDefaultOutlineSize = 2;
	static constexpr int kMinOutlineSize = 1;
	static constexpr int kMaxTextOutlineSize = 20;
	static constexpr int kMaxIconOutlineSize = 10;
	static constexpr size_t kRgbaBytesPerPixel = 4;
	static constexpr size_t kRgbaAlphaOffset = 3;
	static constexpr uint64_t kBitsPerByte = 8ULL;
	static constexpr uint64_t kBitsPerKilobitInt = 1000ULL;
	static constexpr uint64_t kKbpsRoundingOffset = 500ULL;
	static constexpr double kBitsPerKilobit = 1000.0;
	static constexpr double kBitsPerMegabit = 1'000'000.0;
	static constexpr double kBitsPerKilobyte = 8000.0;
	static constexpr double kBitsPerMegabyte = 8'000'000.0;
	static constexpr uint64_t kAutoMbpsHighThreshold = 10'000'000ULL;
	static constexpr uint64_t kAutoMbpsThreshold = 1'000'000ULL;
	static constexpr double kAv1BitrateFactor = 0.50;
	static constexpr double kVp9BitrateFactor = 0.65;
	static constexpr double kHevcBitrateFactor = 0.70;
	static constexpr double kH264BitrateFactor = 1.0;
	static constexpr double kVp8BitrateFactor = 1.10;
	static constexpr double kMpeg4BitrateFactor = 1.60;
	static constexpr double kMjpegBitrateFactor = 6.0;
	static constexpr double kHealthyBitsPerPixel = 0.1 * 30.0;
	static constexpr double kQualityRatioExcellent = 1.0;
	static constexpr double kQualityRatioGood = 0.70;
	static constexpr double kQualityRatioFair = 0.50;
	static constexpr int kQualityBarsExcellent = 4;
	static constexpr int kQualityBarsGood = 3;
	static constexpr int kQualityBarsFair = 2;
	static constexpr int kQualityBarsPoor = 1;
	static constexpr uint32_t kMinIconGap = 4u;
	static constexpr uint32_t kIconGapDivisor = 6u;

	void createTextSource();
	void loadIcon();
	void freeIcon();
	void applyAppearance(obs_data_t *settings, const std::string &text);
	void applyText(const std::string &text);
	void tickStats(float seconds, bool force);
	void drawBackground(uint32_t width, uint32_t height) const;
	void drawIcon(uint32_t iconWidth, uint32_t iconHeight) const;
	void render() const;

	NO_DISCARD uint32_t width() const;
	NO_DISCARD uint32_t height() const;
	NO_DISCARD std::string formatCurrentText(const std::string &trackedName, bool showSourceName,
						 BitrateFormat format, bool hasStats, uint64_t bitrate) const;
	NO_DISCARD bool shouldDrawIcon() const;
	NO_DISCARD IconPlacement iconPlacement(uint32_t textHeight) const;

	obs_source_t *m_source = nullptr;
	obs_source_t *m_textSource = nullptr;
	std::array<CachedIconTexture, kQualityLevelCount> m_iconTextures{};
	gs_effect_t *m_iconEffect = nullptr;
	gs_eparam_t *m_paramImage = nullptr;
	gs_eparam_t *m_paramColor = nullptr;
	gs_eparam_t *m_paramOutlineColor = nullptr;
	gs_eparam_t *m_paramPixelSize = nullptr;
	gs_eparam_t *m_paramOutlineRadius = nullptr;

	mutable std::mutex m_settingsMutex;
	std::string m_trackedName;
	std::string m_shownText;
	BitrateFormat m_format = BitrateFormat::Auto;
	uint32_t m_backgroundColor = 0;
	uint32_t m_iconColor = kDefaultColor;
	uint32_t m_iconOutlineColor = 0;
	int m_backgroundOpacity = kMinOpacity;
	int m_iconOpacity = kMaxOpacity;
	int m_iconOutlineSize = kDefaultOutlineSize;
	int m_iconOutlineOpacity = kMaxOpacity;
	bool m_outline = true;
	bool m_iconOutline = true;
	bool m_showSourceName = true;
	bool m_textChildAdded = false;
	bool m_iconLoaded = false;

	float m_tickAccumulator = 0.0f;
	std::atomic<bool> m_hasCachedStats{false};
	uint64_t m_cachedBitrate = 0;
	int m_cachedLevel = 0;
	bool m_settingsDirty = true;
};
