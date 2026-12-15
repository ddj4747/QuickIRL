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

	static constexpr uint32_t kIconPadding = 96;
	static constexpr float kStatsPollIntervalSec = 0.2f;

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
	std::array<CachedIconTexture, 5> m_iconTextures{};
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
	uint32_t m_iconColor = 0xFFFFFF;
	uint32_t m_iconOutlineColor = 0;
	int m_backgroundOpacity = 0;
	int m_iconOpacity = 100;
	int m_iconOutlineSize = 2;
	int m_iconOutlineOpacity = 100;
	bool m_outline = true;
	bool m_iconOutline = true;
	bool m_showSourceName = true;
	bool m_textChildAdded = false;
	bool m_iconLoaded = false;

	// Video-thread cached stats updated at ~5 Hz in OnVideoTick (zero locks in width/height/render)
	float m_tickAccumulator = 0.0f;
	std::atomic<bool> m_hasCachedStats{false};
	uint64_t m_cachedBitrate = 0;
	int m_cachedLevel = 0;
	bool m_settingsDirty = true;
};
