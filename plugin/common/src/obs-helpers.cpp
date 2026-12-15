#include <obs-helpers.h>

#include <obs-frontend-api.h>
#include <obs.h>

#include <QIcon>
#include <QImage>
#include <QWidget>
#include <cstring>
#include <mutex>
#include <ranges>
#include <stdexcept>

#include <plugin-support.h>
#include <QUrl>

namespace obs_helpers {

QString makeLarixLink(const QString &name, const QString &url, const QString &streamId, const int latencyMs,
		      const int keyframeIntervalSec, const QString &scheme) {
	const QString encodedName = QUrl::toPercentEncoding(name);
	const QString encodedUrl = QUrl::toPercentEncoding(url);
	QString link =
		QStringLiteral("%1://set/v1?conn[][name]=%2&conn[][url]=%3").arg(scheme, encodedName, encodedUrl);

	if (!streamId.isEmpty()) {
		const QString encodedStreamId = QUrl::toPercentEncoding(streamId);
		link += QStringLiteral("&conn[][srtstreamid]=%1&conn[][srtlatency]=%2")
				.arg(encodedStreamId, QString::number(latencyMs));
	}

	if (keyframeIntervalSec > 0) {
		link += QStringLiteral("&enc[vid][keyframe]=%1").arg(QString::number(keyframeIntervalSec));
	}

	return link;
}

QPixmap getQrFromURL(const QString &url, qrcodegen::QrCode::Ecc errCorrection) {
	const QByteArray utf8 = url.toUtf8();
	try {
		const qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(utf8.constData(), errCorrection);

		const int qrSize = qr.getSize();
		constexpr int border = 4;
		const int totalSize = qrSize + (border * 2);

		QImage img(totalSize, totalSize, QImage::Format_Grayscale8);
		img.fill(255);

		for (int y = 0; y < qrSize; y++) {
			uint8_t *row = img.scanLine(y + border) + border;
			for (int x = 0; x < qrSize; x++) {
				if (qr.getModule(x, y)) {
					row[x] = 0;
				}
			}
		}

		return QPixmap::fromImage(img);
	} catch (const std::exception &e) {
		obs_log(LOG_WARNING, "Failed to encode QR code: %s", e.what());
		return {};
	}
}

QIcon getIconFromSource(const obs_source *source) {
	if (!source) {
		return {};
	}

	const char *id = obs_source_get_id(source);
	const obs_icon_type type = obs_source_get_icon_type(id);
	const QWidget *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window());

	if (!mainWindow) {
		static bool logged = false;
		if (!logged) {
			obs_log(LOG_WARNING, "main window unavailable, source icons will not be shown");
			logged = true;
		}
		return {};
	}

	switch (type) {
	case OBS_ICON_TYPE_IMAGE:
		return mainWindow->property("imageIcon").value<QIcon>();
	case OBS_ICON_TYPE_COLOR:
		return mainWindow->property("colorIcon").value<QIcon>();
	case OBS_ICON_TYPE_SLIDESHOW:
		return mainWindow->property("slideshowIcon").value<QIcon>();
	case OBS_ICON_TYPE_AUDIO_INPUT:
		return mainWindow->property("audioInputIcon").value<QIcon>();
	case OBS_ICON_TYPE_AUDIO_OUTPUT:
		return mainWindow->property("audioOutputIcon").value<QIcon>();
	case OBS_ICON_TYPE_PROCESS_AUDIO_OUTPUT:
		return mainWindow->property("audioProcessOutputIcon").value<QIcon>();
	case OBS_ICON_TYPE_DESKTOP_CAPTURE:
		return mainWindow->property("desktopCapIcon").value<QIcon>();
	case OBS_ICON_TYPE_WINDOW_CAPTURE:
		return mainWindow->property("windowCapIcon").value<QIcon>();
	case OBS_ICON_TYPE_GAME_CAPTURE:
		return mainWindow->property("gameCapIcon").value<QIcon>();
	case OBS_ICON_TYPE_CAMERA:
		return mainWindow->property("cameraIcon").value<QIcon>();
	case OBS_ICON_TYPE_TEXT:
		return mainWindow->property("textIcon").value<QIcon>();
	case OBS_ICON_TYPE_MEDIA:
		return mainWindow->property("mediaIcon").value<QIcon>();
	case OBS_ICON_TYPE_BROWSER:
		return mainWindow->property("browserIcon").value<QIcon>();
	case OBS_ICON_TYPE_UNKNOWN:
	default:
		return mainWindow->property("defaultIcon").value<QIcon>();
	}
}

QIcon getIconFromPath(const QString &path) {
	const bool darkTheme = obs_frontend_is_theme_dark();
	const QString resource = QString("theme:%1/%2").arg(darkTheme ? "Dark" : "Light").arg(path);
	return QIcon(resource);
}

namespace {
std::vector<std::pair<uint64_t, std::function<void(calldata_t *cd)>>> s_callbacks;
uint64_t s_currentId = 1;
bool s_signalsConnected = false;
std::mutex s_callbacksMutex;
std::mutex s_signalRegistrationMutex;

void onSourceListChange(void *, calldata_t *cd) {
	std::vector<std::function<void(calldata_t *)>> snapshot;
	{
		std::lock_guard<std::mutex> lock(s_callbacksMutex);
		snapshot.reserve(s_callbacks.size());
		for (const auto &callback : s_callbacks | std::views::values) {
			snapshot.push_back(callback);
		}
	}
	for (const auto &callback : snapshot) {
		callback(cd);
	}
}
} // namespace

void disconnectSourceEditSignals(const uint64_t id) {
	if (id == 0) {
		return;
	}

	std::lock_guard<std::mutex> registrationLock(s_signalRegistrationMutex);
	bool disconnectSignals = false;
	{
		std::lock_guard<std::mutex> lock(s_callbacksMutex);
		std::vector<std::pair<uint64_t, std::function<void(calldata_t *)>>>::iterator it = s_callbacks.begin();
		bool found = false;

		while (it != s_callbacks.end()) {
			if (it->first == id) {
				s_callbacks.erase(it);
				found = true;
				break;
			}

			++it;
		}

		if (!found) {
			return;
		}

		disconnectSignals = s_callbacks.empty();
	}

	if (disconnectSignals && s_signalsConnected) {
		signal_handler_t *handler = obs_get_signal_handler();
		if (!handler) {
			s_signalsConnected = false;
			return;
		}

		signal_handler_disconnect(handler, "source_create", onSourceListChange, nullptr);
		signal_handler_disconnect(handler, "source_destroy", onSourceListChange, nullptr);
		signal_handler_disconnect(handler, "source_rename", onSourceListChange, nullptr);
		s_signalsConnected = false;
	}
}

uint64_t connectSourceEditSignals(std::function<void(calldata_t *cd)> callback) {
	std::lock_guard<std::mutex> registrationLock(s_signalRegistrationMutex);
	uint64_t id;

	{
		std::lock_guard<std::mutex> lock(s_callbacksMutex);
		id = s_currentId++;
		s_callbacks.emplace_back(id, std::move(callback));
	}

	if (!s_signalsConnected) {
		signal_handler_t *handler = obs_get_signal_handler();
		if (!handler) {
			obs_log(LOG_WARNING, "obs_get_signal_handler returned null; source edit signals not connected");
			return id;
		}

		signal_handler_connect(handler, "source_create", onSourceListChange, nullptr);
		signal_handler_connect(handler, "source_destroy", onSourceListChange, nullptr);
		signal_handler_connect(handler, "source_rename", onSourceListChange, nullptr);
		s_signalsConnected = true;
	}

	return id;
}

} // namespace obs_helpers
