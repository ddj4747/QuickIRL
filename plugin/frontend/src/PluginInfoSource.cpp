#include <PluginInfoSource.h>
#include <PluginSource.h>

#include <QByteArray>
#include <QImage>
#include <algorithm>
#include <format>
#include <optional>
#include <string_view>

vec4 PluginInfoSource::straightColor(const uint32_t color, const int opacity) {
	const float alpha =
		static_cast<float>(std::clamp(opacity, kMinOpacity, kMaxOpacity)) / static_cast<float>(kMaxOpacity);
	vec4 result;
	vec4_set(&result, static_cast<float>(color & kColorChannelMask) / kMaxColorChannel,
		 static_cast<float>((color >> kGreenChannelShift) & kColorChannelMask) / kMaxColorChannel,
		 static_cast<float>((color >> kBlueChannelShift) & kColorChannelMask) / kMaxColorChannel, alpha);
	return result;
}

void PluginInfoSource::setOutlineFieldsVisible(obs_properties_t *props, const bool outline) {
	obs_property_set_visible(obs_properties_get(props, "outline_size"), outline);
	obs_property_set_visible(obs_properties_get(props, "outline_color"), outline);
	obs_property_set_visible(obs_properties_get(props, "outline_opacity"), outline);
}

bool PluginInfoSource::onOutlineChanged(obs_properties_t *props, obs_property_t *, obs_data_t *settings) {
	setOutlineFieldsVisible(props, obs_data_get_bool(settings, "outline"));
	return true;
}

void PluginInfoSource::setIconOutlineFieldsVisible(obs_properties_t *props, const bool outline) {
	obs_property_set_visible(obs_properties_get(props, "IconOutlineSize"), outline);
	obs_property_set_visible(obs_properties_get(props, "IconOutlineColor"), outline);
	obs_property_set_visible(obs_properties_get(props, "IconOutlineOpacity"), outline);
}

bool PluginInfoSource::onIconOutlineChanged(obs_properties_t *props, obs_property_t *, obs_data_t *settings) {
	setIconOutlineFieldsVisible(props, obs_data_get_bool(settings, "IconOutline"));
	return true;
}

void PluginInfoSource::setFontDefaults(obs_data_t *settings) {
	obs_data_t *font = obs_data_create();
	obs_data_set_default_string(font, "face", "Arial");
	obs_data_set_default_string(font, "style", "Regular");
	obs_data_set_default_int(font, "size", kDefaultFontSize);
	obs_data_set_default_int(font, "flags", 0);
	obs_data_set_default_obj(settings, "font", font);
	obs_data_release(font);
}

void PluginInfoSource::registerType() {
	obs_source_info info{};

	info.id = id();
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	info.get_name = OnGetName;
	info.create = OnCreate;
	info.destroy = OnDestroy;
	info.get_width = OnGetWidth;
	info.get_height = OnGetHeight;
	info.get_properties = OnGetProperties;
	info.get_defaults = OnGetDefaults;
	info.update = OnUpdate;
	info.video_tick = OnVideoTick;
	info.video_render = OnVideoRender;

	obs_register_source(&info);
}

PluginInfoSource *PluginInfoSource::fromSource(obs_source_t *source) {
	return static_cast<PluginInfoSource *>(obs_obj_get_data(source));
}

const char *PluginInfoSource::id() {
	static const QByteArray cached = QByteArray(PLUGIN_NAME) + " Info Source";
	return cached.constData();
}

PluginInfoSource::PluginInfoSource(obs_data_t *settings, obs_source_t *source) : m_source(source) {
	createTextSource();
	loadIcon();
	readSettings(settings, this);
	tickStats(0.0f, true);
	applyAppearance(settings, m_shownText);
}

PluginInfoSource::~PluginInfoSource() {
	if (m_textSource) {
		if (m_textChildAdded) {
			obs_source_remove_active_child(m_source, m_textSource);
		}
		obs_source_release(m_textSource);
		m_textSource = nullptr;
	}

	obs_enter_graphics();
	freeIcon();
	obs_leave_graphics();
}

void PluginInfoSource::createTextSource() {
	obs_data_t *settings = obs_data_create();
	obs_data_set_string(settings, "text", "");
	obs_data_set_bool(settings, "antialiasing", true);
#ifdef _WIN32
	const char *textSourceId = "text_gdiplus";
#else
	const char *textSourceId = "text_ft2_source";
#endif
	m_textSource = obs_source_create_private(textSourceId, "info-text", settings);
	obs_data_release(settings);

	if (!m_textSource) {
		obs_log(LOG_ERROR, "Failed to create %s source", textSourceId);
		return;
	}

	m_textChildAdded = obs_source_add_active_child(m_source, m_textSource);
}

void PluginInfoSource::loadIcon() {
	struct PendingAlpha {
		uint32_t maskWidth = 0;
		uint32_t paddedWidth = 0;
		uint32_t paddedHeight = 0;
		std::vector<uint8_t> alpha;
	};

	std::array<PendingAlpha, kQualityLevelCount> pending{};

	for (int level = 0; level < static_cast<int>(m_iconTextures.size()); ++level) {
		const std::string fileName = std::format("quality-{}.png", level);
		char *path = obs_module_file(fileName.c_str());
		if (!path) {
			obs_log(LOG_WARNING, "Quality icon %s was not found", fileName.c_str());
			return;
		}

		const QImage loaded(QString::fromUtf8(path));
		bfree(path);

		if (loaded.isNull() || loaded.width() <= 0 || loaded.height() <= 0) {
			obs_log(LOG_WARNING, "Failed to read quality icon %s", fileName.c_str());
			return;
		}

		const QImage rgba = loaded.convertToFormat(QImage::Format_RGBA8888);
		const uint32_t width = static_cast<uint32_t>(rgba.width());
		const uint32_t height = static_cast<uint32_t>(rgba.height());
		const uint32_t paddedWidth = width + kIconPadding * 2;
		const uint32_t paddedHeight = height + kIconPadding * 2;

		PendingAlpha &dst = pending[static_cast<size_t>(level)];
		dst.maskWidth = width;
		dst.paddedWidth = paddedWidth;
		dst.paddedHeight = paddedHeight;
		dst.alpha.assign(static_cast<size_t>(paddedWidth) * paddedHeight, 0);

		for (uint32_t row = 0; row < height; ++row) {
			const uint8_t *const scanLine = rgba.constScanLine(static_cast<int>(row));
			uint8_t *const destRow =
				dst.alpha.data() + static_cast<size_t>(row + kIconPadding) * paddedWidth + kIconPadding;
			for (uint32_t col = 0; col < width; ++col) {
				destRow[col] =
					scanLine[static_cast<size_t>(col) * kRgbaBytesPerPixel + kRgbaAlphaOffset];
			}
		}
	}

	char *effectPath = obs_module_file("bitrate-icon.effect");
	char *error = nullptr;
	obs_enter_graphics();
	if (effectPath) {
		m_iconEffect = gs_effect_create_from_file(effectPath, &error);
	}
	if (m_iconEffect) {
		m_paramImage = gs_effect_get_param_by_name(m_iconEffect, "image");
		m_paramColor = gs_effect_get_param_by_name(m_iconEffect, "color");
		m_paramOutlineColor = gs_effect_get_param_by_name(m_iconEffect, "outline_color");
		m_paramPixelSize = gs_effect_get_param_by_name(m_iconEffect, "pixel_size");
		m_paramOutlineRadius = gs_effect_get_param_by_name(m_iconEffect, "outline_radius");

		bool allUploaded = true;
		for (size_t level = 0; level < m_iconTextures.size(); ++level) {
			const PendingAlpha &src = pending[level];
			const uint8_t *dataPtr = src.alpha.data();
			gs_texture_t *tex =
				gs_texture_create(src.paddedWidth, src.paddedHeight, GS_A8, 1, &dataPtr, 0);
			if (!tex) {
				allUploaded = false;
				break;
			}
			m_iconTextures[level] = CachedIconTexture{tex, src.maskWidth, src.paddedWidth, src.paddedHeight};
		}

		if (allUploaded) {
			m_iconLoaded = true;
		} else {
			freeIcon();
		}
	}
	obs_leave_graphics();
	bfree(effectPath);
	if (error) {
		obs_log(LOG_WARNING, "Failed to create bitrate icon effect: %s", error);
		bfree(error);
	}
	if (!m_iconEffect) {
		obs_log(LOG_WARNING, "Failed to load bitrate icon effect");
	}
}

void PluginInfoSource::freeIcon() {
	if (m_iconEffect) {
		gs_effect_destroy(m_iconEffect);
		m_iconEffect = nullptr;
	}
	m_paramImage = nullptr;
	m_paramColor = nullptr;
	m_paramOutlineColor = nullptr;
	m_paramPixelSize = nullptr;
	m_paramOutlineRadius = nullptr;
	for (CachedIconTexture &entry : m_iconTextures) {
		if (entry.texture) {
			gs_texture_destroy(entry.texture);
		}
		entry = {};
	}
	m_iconLoaded = false;
}

void PluginInfoSource::applyAppearance(obs_data_t *settings, const std::string &text) {
	m_shownText = text;
	if (!m_textSource) {
		return;
	}

	obs_data_t *textSettings = obs_source_get_settings(m_textSource);
	obs_data_t *font = obs_data_get_obj(settings, "font");
	if (font) {
		obs_data_set_obj(textSettings, "font", font);
		obs_data_release(font);
	}

	obs_data_set_int(textSettings, "color", obs_data_get_int(settings, "color"));
	obs_data_set_int(textSettings, "opacity", obs_data_get_int(settings, "opacity"));
	obs_data_set_bool(textSettings, "outline", obs_data_get_bool(settings, "outline"));
	obs_data_set_int(textSettings, "outline_size", obs_data_get_int(settings, "outline_size"));
	obs_data_set_int(textSettings, "outline_color", obs_data_get_int(settings, "outline_color"));
	obs_data_set_int(textSettings, "outline_opacity", obs_data_get_int(settings, "outline_opacity"));
	obs_data_set_int(textSettings, "bk_color", 0);
	obs_data_set_int(textSettings, "bk_opacity", 0);
	obs_data_set_bool(textSettings, "antialiasing", true);
	obs_data_set_string(textSettings, "text", text.c_str());

	obs_source_update(m_textSource, textSettings);
	obs_data_release(textSettings);
}

void PluginInfoSource::applyText(const std::string &text) {
	if (!m_textSource || text == m_shownText) {
		return;
	}

	m_shownText = text;
	obs_data_t *textSettings = obs_source_get_settings(m_textSource);
	obs_data_set_string(textSettings, "text", text.c_str());
	obs_source_update(m_textSource, textSettings);
	obs_data_release(textSettings);
}

void PluginInfoSource::tickStats(const float seconds, const bool force) {
	m_tickAccumulator += seconds;
	if (!force && !m_settingsDirty && m_tickAccumulator < kStatsPollIntervalSec) {
		return;
	}

	m_tickAccumulator = 0.0f;

	std::string trackedName;
	bool showSourceName = true;
	BitrateFormat format = BitrateFormat::Auto;
	{
		std::lock_guard<std::mutex> lock(m_settingsMutex);
		trackedName = m_trackedName;
		showSourceName = m_showSourceName;
		format = m_format;
		m_settingsDirty = false;
	}

	const std::optional<PluginSource::StreamStats> stats =
		trackedName.empty() ? std::nullopt : PluginSource::statsForName(trackedName);
	const bool hasStats = stats.has_value();
	const uint64_t bitrate = hasStats ? stats->bitrate : 0ULL;
	const int level = hasStats ? std::clamp(qualityBars(stats->bitrate, stats->width, stats->height, stats->codec),
						0, kMaxQualityLevel)
				   : 0;

	const bool hadCachedStats = m_hasCachedStats.load();
	const bool changed = force || hasStats != hadCachedStats || bitrate != m_cachedBitrate || m_shownText.empty();
	m_hasCachedStats.store(hasStats);
	m_cachedBitrate = bitrate;
	m_cachedLevel = level;

	if (changed) {
		applyText(formatCurrentText(trackedName, showSourceName, format, hasStats, bitrate));
	}
}

PluginInfoSource::BitrateFormat PluginInfoSource::bitrateFormatFromString(const char *value) {
	const std::string_view format = value ? value : "";
	if (format == "bps") {
		return BitrateFormat::Bits;
	}
	if (format == "kbps") {
		return BitrateFormat::Kilobits;
	}
	if (format == "mbps") {
		return BitrateFormat::Megabits;
	}
	if (format == "Bps") {
		return BitrateFormat::Bytes;
	}
	if (format == "KBps") {
		return BitrateFormat::Kilobytes;
	}
	if (format == "MBps") {
		return BitrateFormat::Megabytes;
	}
	return BitrateFormat::Auto;
}

std::string PluginInfoSource::formatBitrate(const uint64_t bitsPerSecond, const BitrateFormat format) {
	switch (format) {
	case BitrateFormat::Bits:
		return std::format("{} bps", bitsPerSecond);
	case BitrateFormat::Kilobits:
		return std::format("{:.1f} kbps", static_cast<double>(bitsPerSecond) / kBitsPerKilobit);
	case BitrateFormat::Megabits:
		return std::format("{:.2f} Mbps", static_cast<double>(bitsPerSecond) / kBitsPerMegabit);
	case BitrateFormat::Bytes:
		return std::format("{} B/s", bitsPerSecond / kBitsPerByte);
	case BitrateFormat::Kilobytes:
		return std::format("{:.1f} KB/s", static_cast<double>(bitsPerSecond) / kBitsPerKilobyte);
	case BitrateFormat::Megabytes:
		return std::format("{:.2f} MB/s", static_cast<double>(bitsPerSecond) / kBitsPerMegabyte);
	case BitrateFormat::Auto:
		break;
	}

	if (bitsPerSecond >= kAutoMbpsHighThreshold) {
		return std::format("{:.0f} Mbps", static_cast<double>(bitsPerSecond) / kBitsPerMegabit);
	}
	if (bitsPerSecond >= kAutoMbpsThreshold) {
		return std::format("{:.1f} Mbps", static_cast<double>(bitsPerSecond) / kBitsPerMegabit);
	}
	return std::format("{} kbps", (bitsPerSecond + kKbpsRoundingOffset) / kBitsPerKilobitInt);
}

std::string PluginInfoSource::formatCurrentText(const std::string &trackedName, const bool showSourceName,
						const BitrateFormat format, const bool hasStats,
						const uint64_t bitrate) const {
	if (trackedName.empty()) {
		return "No source";
	}

	if (!hasStats) {
		if (!showSourceName) {
			return "unavailable";
		}
		return std::format("{}: unavailable", trackedName);
	}

	const std::string formatted = formatBitrate(bitrate, format);
	if (!showSourceName) {
		return formatted;
	}
	return std::format("{}: {}", trackedName, formatted);
}

double PluginInfoSource::codecBitrateFactor(const int codecId) {
	switch (static_cast<AVCodecID>(codecId)) {
	case AV_CODEC_ID_AV1:
		return kAv1BitrateFactor;
	case AV_CODEC_ID_VP9:
		return kVp9BitrateFactor;
	case AV_CODEC_ID_HEVC:
		return kHevcBitrateFactor;
	case AV_CODEC_ID_H264:
		return kH264BitrateFactor;
	case AV_CODEC_ID_VP8:
		return kVp8BitrateFactor;
	case AV_CODEC_ID_MPEG4:
		return kMpeg4BitrateFactor;
	case AV_CODEC_ID_MJPEG:
		return kMjpegBitrateFactor;
	default:
		return kH264BitrateFactor;
	}
}

int PluginInfoSource::qualityBars(const uint64_t bitsPerSecond, const uint32_t width, const uint32_t height,
				  const int codecId) {
	if (bitsPerSecond == 0 || width == 0 || height == 0) {
		return 0;
	}

	const double pixels = static_cast<double>(width) * static_cast<double>(height);
	const double ratio =
		(static_cast<double>(bitsPerSecond) / pixels) / (kHealthyBitsPerPixel * codecBitrateFactor(codecId));
	if (ratio >= kQualityRatioExcellent) {
		return kQualityBarsExcellent;
	}
	if (ratio >= kQualityRatioGood) {
		return kQualityBarsGood;
	}
	if (ratio >= kQualityRatioFair) {
		return kQualityBarsFair;
	}
	return kQualityBarsPoor;
}

bool PluginInfoSource::shouldDrawIcon() const {
	return m_iconLoaded && m_hasCachedStats.load();
}

PluginInfoSource::IconPlacement PluginInfoSource::iconPlacement(const uint32_t textHeight) const {
	IconPlacement placement;
	if (!shouldDrawIcon() || textHeight == 0) {
		return placement;
	}

	const uint32_t maskWidth = m_iconTextures[0].maskWidth;
	if (maskWidth == 0) {
		return placement;
	}

	const uint32_t paddedWidth = maskWidth + kIconPadding * 2;
	placement.height = std::max(1u, textHeight * paddedWidth / maskWidth);
	placement.width = placement.height;
	placement.gap = std::max(kMinIconGap, textHeight / kIconGapDivisor);
	placement.offsetY = textHeight > placement.height ? (textHeight - placement.height) / 2u : 0u;
	return placement;
}

uint32_t PluginInfoSource::width() const {
	if (!m_textSource) {
		return 0;
	}

	const uint32_t textWidth = obs_source_get_width(m_textSource);
	const IconPlacement icon = iconPlacement(obs_source_get_height(m_textSource));
	if (icon.width == 0) {
		return textWidth;
	}
	return textWidth + icon.gap + icon.width;
}

uint32_t PluginInfoSource::height() const {
	if (!m_textSource) {
		return 0;
	}

	const uint32_t textHeight = obs_source_get_height(m_textSource);
	return std::max(textHeight, iconPlacement(textHeight).height);
}

void PluginInfoSource::drawIcon(const uint32_t iconWidth, const uint32_t iconHeight) const {
	if (!m_iconLoaded || !m_iconEffect || !m_hasCachedStats.load() || iconWidth == 0 ||
	    iconHeight == 0) {
		return;
	}

	const int level = std::clamp(m_cachedLevel, 0, static_cast<int>(m_iconTextures.size()) - 1);
	const CachedIconTexture &entry = m_iconTextures[static_cast<size_t>(level)];
	if (!entry.texture || entry.textureWidth == 0 || entry.textureHeight == 0) {
		return;
	}

	const vec4 fill = straightColor(m_iconColor, m_iconOpacity);
	const vec4 stroke = straightColor(m_iconOutlineColor, m_iconOutline ? m_iconOutlineOpacity : 0);
	const float radius = m_iconOutline
				     ? static_cast<float>(std::max(m_iconOutlineSize, 0)) *
					       static_cast<float>(entry.textureWidth) / static_cast<float>(iconWidth)
				     : 0.0f;
	vec2 pixelSize;
	vec2_set(&pixelSize, 1.0f / static_cast<float>(entry.textureWidth),
		 1.0f / static_cast<float>(entry.textureHeight));

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_set_texture(m_paramImage, entry.texture);
	gs_effect_set_vec4(m_paramColor, &fill);
	gs_effect_set_vec4(m_paramOutlineColor, &stroke);
	gs_effect_set_vec2(m_paramPixelSize, &pixelSize);
	gs_effect_set_float(m_paramOutlineRadius, radius);
	while (gs_effect_loop(m_iconEffect, "Draw")) {
		gs_draw_sprite(entry.texture, 0, iconWidth, iconHeight);
	}
	gs_blend_state_pop();
}

void PluginInfoSource::drawBackground(const uint32_t width, const uint32_t height) const {
	if (width == 0 || height == 0 || m_backgroundOpacity <= 0) {
		return;
	}

	const vec4 color = straightColor(m_backgroundColor, m_backgroundOpacity);

	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &color);
	while (gs_effect_loop(solid, "Solid")) {
		gs_draw_sprite(nullptr, 0, width, height);
	}
}

void PluginInfoSource::render() const {
	if (!m_textSource) {
		return;
	}

	const uint32_t textWidth = obs_source_get_width(m_textSource);
	const uint32_t textHeight = obs_source_get_height(m_textSource);
	const IconPlacement icon = iconPlacement(textHeight);
	const uint32_t sourceHeight = std::max(textHeight, icon.height);
	const uint32_t fullWidth = icon.width == 0 ? textWidth : textWidth + icon.gap + icon.width;
	const float textY = sourceHeight > textHeight ? static_cast<float>(sourceHeight - textHeight) * 0.5f : 0.0f;
	drawBackground(fullWidth, sourceHeight);

	gs_matrix_push();
	gs_matrix_translate3f(0.0f, textY, 0.0f);
	obs_source_video_render(m_textSource);
	gs_matrix_pop();

	if (icon.width == 0) {
		return;
	}

	const float iconY = sourceHeight > icon.height ? static_cast<float>(sourceHeight - icon.height) * 0.5f : 0.0f;
	gs_matrix_push();
	gs_matrix_translate3f(static_cast<float>(textWidth + icon.gap), iconY, 0.0f);
	drawIcon(icon.width, icon.height);
	gs_matrix_pop();
}

const char *PluginInfoSource::OnGetName(void *) {
	static const QByteArray name = QByteArray(PLUGIN_DISPLAY_NAME) + " Info Source";
	return name.constData();
}

void *PluginInfoSource::OnCreate(obs_data_t *settings, obs_source_t *source) {
	return new PluginInfoSource(settings, source);
}

void PluginInfoSource::OnDestroy(void *data) {
	delete static_cast<PluginInfoSource *>(data);
}

uint32_t PluginInfoSource::OnGetWidth(void *data) {
	return static_cast<PluginInfoSource *>(data)->width();
}

uint32_t PluginInfoSource::OnGetHeight(void *data) {
	return static_cast<PluginInfoSource *>(data)->height();
}

obs_properties_t *PluginInfoSource::OnGetProperties(void *data) {
	const PluginInfoSource *info = static_cast<PluginInfoSource *>(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *sourceList = obs_properties_add_list(props, "TrackedSource", "Tracked source",
							     OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);

	std::string trackedName;
	bool outlineEnabled = true;
	bool iconOutlineEnabled = true;
	if (info) {
		std::lock_guard<std::mutex> lock(info->m_settingsMutex);
		trackedName = info->m_trackedName;
		outlineEnabled = info->m_outline;
		iconOutlineEnabled = info->m_iconOutline;
	}

	std::vector<std::string> names = PluginSource::sourceNames();
	if (!trackedName.empty() && std::ranges::find(names, trackedName) == names.end()) {
		names.push_back(trackedName);
		std::ranges::sort(names);
	}

	for (const std::string &name : names) {
		obs_property_list_add_string(sourceList, name.c_str(), name.c_str());
	}

	obs_properties_add_bool(props, "ShowSourceName", "Show source name");

	obs_property_t *formatList = obs_properties_add_list(props, "BitrateFormat", "Bitrate format",
							     OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(formatList, "Auto", "auto");
	obs_property_list_add_string(formatList, "bps", "bps");
	obs_property_list_add_string(formatList, "kbps", "kbps");
	obs_property_list_add_string(formatList, "Mbps", "mbps");
	obs_property_list_add_string(formatList, "B/s", "Bps");
	obs_property_list_add_string(formatList, "KB/s", "KBps");
	obs_property_list_add_string(formatList, "MB/s", "MBps");

	obs_properties_t *textProps = obs_properties_create();
	obs_properties_add_font(textProps, "font", "Font");
	obs_properties_add_color(textProps, "color", "Text color");
	obs_properties_add_int_slider(textProps, "opacity", "Text opacity", kMinOpacity, kMaxOpacity, 1);
	obs_property_t *outline = obs_properties_add_bool(textProps, "outline", "Outline");
	obs_property_set_modified_callback(outline, onOutlineChanged);
	obs_properties_add_int_slider(textProps, "outline_size", "Outline size", kMinOutlineSize, kMaxTextOutlineSize,
				      1);
	obs_properties_add_color(textProps, "outline_color", "Outline color");
	obs_properties_add_int_slider(textProps, "outline_opacity", "Outline opacity", kMinOpacity, kMaxOpacity, 1);
	obs_properties_add_color(textProps, "bk_color", "Background color");
	obs_properties_add_int_slider(textProps, "bk_opacity", "Background opacity", kMinOpacity, kMaxOpacity, 1);
	setOutlineFieldsVisible(textProps, outlineEnabled);
	obs_properties_add_group(props, "TextStyle", "Text", OBS_GROUP_NORMAL, textProps);

	obs_properties_t *iconProps = obs_properties_create();
	obs_properties_add_color(iconProps, "IconColor", "Color");
	obs_properties_add_int_slider(iconProps, "IconOpacity", "Opacity", kMinOpacity, kMaxOpacity, 1);
	obs_property_t *iconOutline = obs_properties_add_bool(iconProps, "IconOutline", "Outline");
	obs_property_set_modified_callback(iconOutline, onIconOutlineChanged);
	obs_properties_add_int_slider(iconProps, "IconOutlineSize", "Outline size", kMinOutlineSize,
				      kMaxIconOutlineSize, 1);
	obs_properties_add_color(iconProps, "IconOutlineColor", "Outline color");
	obs_properties_add_int_slider(iconProps, "IconOutlineOpacity", "Outline opacity", kMinOpacity, kMaxOpacity, 1);
	setIconOutlineFieldsVisible(iconProps, iconOutlineEnabled);
	obs_properties_add_group(props, "IconStyle", "Icon", OBS_GROUP_NORMAL, iconProps);

	return props;
}

void PluginInfoSource::OnGetDefaults(obs_data_t *settings) {
	obs_data_set_default_string(settings, "TrackedSource", "");
	obs_data_set_default_bool(settings, "ShowSourceName", true);
	obs_data_set_default_string(settings, "BitrateFormat", "auto");
	setFontDefaults(settings);
	obs_data_set_default_int(settings, "color", kDefaultColor);
	obs_data_set_default_int(settings, "opacity", kMaxOpacity);
	obs_data_set_default_bool(settings, "outline", true);
	obs_data_set_default_int(settings, "outline_size", kDefaultOutlineSize);
	obs_data_set_default_int(settings, "outline_color", 0);
	obs_data_set_default_int(settings, "outline_opacity", kMaxOpacity);
	obs_data_set_default_int(settings, "bk_color", 0);
	obs_data_set_default_int(settings, "bk_opacity", kMinOpacity);
	obs_data_set_default_int(settings, "IconColor", kDefaultColor);
	obs_data_set_default_int(settings, "IconOpacity", kMaxOpacity);
	obs_data_set_default_bool(settings, "IconOutline", true);
	obs_data_set_default_int(settings, "IconOutlineSize", kDefaultOutlineSize);
	obs_data_set_default_int(settings, "IconOutlineColor", 0);
	obs_data_set_default_int(settings, "IconOutlineOpacity", kMaxOpacity);
}

void PluginInfoSource::OnUpdate(void *data, obs_data_t *settings) {
	PluginInfoSource *source = static_cast<PluginInfoSource *>(data);
	readSettings(settings, source);
	source->tickStats(0.0f, true);
	source->applyAppearance(settings, source->m_shownText);
}

void PluginInfoSource::OnVideoTick(void *data, const float seconds) {
	static_cast<PluginInfoSource *>(data)->tickStats(seconds, false);
}

void PluginInfoSource::OnVideoRender(void *data, gs_effect_t *) {
	static_cast<PluginInfoSource *>(data)->render();
}

void PluginInfoSource::readSettings(obs_data_t *settings, PluginInfoSource *source) {
	std::lock_guard<std::mutex> lock(source->m_settingsMutex);
	const char *trackedSource = obs_data_get_string(settings, "TrackedSource");
	source->m_trackedName = trackedSource ? trackedSource : "";
	source->m_showSourceName = obs_data_get_bool(settings, "ShowSourceName");
	source->m_format = bitrateFormatFromString(obs_data_get_string(settings, "BitrateFormat"));
	source->m_outline = obs_data_get_bool(settings, "outline");
	source->m_backgroundColor = static_cast<uint32_t>(obs_data_get_int(settings, "bk_color"));
	source->m_backgroundOpacity = static_cast<int>(obs_data_get_int(settings, "bk_opacity"));
	source->m_iconColor = static_cast<uint32_t>(obs_data_get_int(settings, "IconColor"));
	source->m_iconOpacity = static_cast<int>(obs_data_get_int(settings, "IconOpacity"));
	source->m_iconOutline = obs_data_get_bool(settings, "IconOutline");
	source->m_iconOutlineSize = static_cast<int>(obs_data_get_int(settings, "IconOutlineSize"));
	source->m_iconOutlineColor = static_cast<uint32_t>(obs_data_get_int(settings, "IconOutlineColor"));
	source->m_iconOutlineOpacity = static_cast<int>(obs_data_get_int(settings, "IconOutlineOpacity"));
	source->m_settingsDirty = true;
}
