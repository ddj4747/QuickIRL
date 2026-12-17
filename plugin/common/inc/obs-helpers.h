#pragma once

#include <QIcon>
#include <QPixmap>
#include <QString>
#include <callback/calldata.h>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include <qrcodegen/qrcodegen.hpp>

struct obs_source;

#ifndef NO_DISCARD
#define NO_DISCARD [[nodiscard]]
#endif

class obs_helpers final {
public:
	obs_helpers() = delete;

	static QIcon getIconFromSource(const obs_source *source);
	static QIcon getIconFromPath(const QString &path);
	NO_DISCARD static uint64_t connectSourceEditSignals(std::function<void(calldata_t *cd)> callback);
	static void disconnectSourceEditSignals(uint64_t id);
	static QPixmap getQrFromURL(const QString &url, qrcodegen::QrCode::Ecc errCorrection);
	static QString makeLarixLink(const QString &name, const QString &url, const QString &streamId, int latencyMs,
				     int keyframeIntervalSec, const QString &scheme = QStringLiteral("larix"));

	static QString fromStdString(const std::string &str) {
		return QString::fromUtf8(str.data(), static_cast<qsizetype>(str.size()));
	}

	static std::string toStdString(const QString &str) {
		const QByteArray utf8 = str.toUtf8();
		return {utf8.constData(), static_cast<size_t>(utf8.size())};
	}

private:
	static constexpr int c_qrBorderModules = 4;
	static constexpr uint8_t c_qrWhitePixel = 255;
	static constexpr uint8_t c_qrBlackPixel = 0;

	static void onSourceListChange(void *data, calldata_t *cd);

	static std::vector<std::pair<uint64_t, std::function<void(calldata_t *cd)>>> s_callbacks;
	static uint64_t s_currentId;
	static bool s_signalsConnected;
	static std::mutex s_callbacksMutex;
	static std::mutex s_signalRegistrationMutex;
};
