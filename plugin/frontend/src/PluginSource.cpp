#include <PluginSource.h>
#include <RelayConnectionHandler.h>
#include <UpnpConnectionHandler.h>

#include "EventManager.h"
#include "PluginDock.h"
#include "PluginFrontend.h"

#include <AppQrRow.h>
#include <GoIRLStreamHandler.h>
#include <GoIRL_Process.h>
#include <MediamtxStreamHandler.h>
#include <obs-helpers.h>

#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QCoreApplication>
#include <QFormLayout>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <magic_enum/magic_enum.hpp>
#include <algorithm>
#include <format>
#include <utility>
#include <QUuid>

std::mutex PluginSource::s_instancesMutex;
std::set<PluginSource *> PluginSource::s_instances;
std::atomic<bool> PluginSource::s_shutdownPrepared = false;

bool PluginSource::isPullProtocol(const char *protocol) {
	return QString::fromUtf8(protocol) == QStringLiteral("Pull");
}

bool PluginSource::updatePullProperties(void *data, obs_properties_t *props, obs_property_t *, obs_data_t *settings) {
	const bool pull = isPullProtocol(obs_data_get_string(settings, "Protocol"));
	const bool invalid =
		!MediamtxManager::supportedPullUrl(QString::fromUtf8(obs_data_get_string(settings, "StreamUrl")));

	obs_property_set_enabled(obs_properties_get(props, "StreamUrl"), pull);
	obs_property_set_visible(obs_properties_get(props, "PullUrlRequired"), pull && invalid);
	static_cast<PluginSource *>(data)->scheduleAppQrCodes(!pull);

	return true;
}

const char *PluginSource::id() {
	static const QByteArray cached = QByteArray(PLUGIN_NAME) + " Source";
	return cached.constData();
}

void PluginSource::registerType() {
	obs_source_info info{};

	info.id = id();
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO;
	info.get_name = OnGetName;
	info.create = OnCreate;
	info.destroy = OnDestroy;
	info.get_width = OnGetWidth;
	info.get_height = OnGetHeight;
	info.get_properties = OnGetProperties;
	info.get_defaults = OnGetDefaults;
	info.update = OnUpdate;
	info.activate = OnActivate;
	info.deactivate = OnDeactivate;

	obs_register_source(&info);
}

obs_source_t *PluginSource::create(const QString &name) {
	return obs_source_create(id(), name.toUtf8().constData(), nullptr, nullptr);
}

PluginSource *PluginSource::fromSource(obs_source_t *source) {
	return static_cast<PluginSource *>(obs_obj_get_data(source));
}

void PluginSource::prepareForShutdown() {
	std::vector<obs_source_t *> sources;
	{
		std::lock_guard<std::mutex> lock(s_instancesMutex);
		s_shutdownPrepared.store(true);
		sources.reserve(s_instances.size());
		for (PluginSource *const source : s_instances) {
			if (obs_source_t *const ref = obs_source_get_ref(source->m_source)) {
				sources.push_back(ref);
			}
		}
	}

	for (obs_source_t *const obsSource : sources) {
		if (PluginSource *const source = fromSource(obsSource)) {
			source->prepareInstanceForShutdown();
		}
		obs_source_release(obsSource);
	}
	MediamtxStreamHandler::prepareForShutdown();
}

void PluginSource::refreshConnections() {
	std::vector<obs_source_t *> sources;
	{
		std::lock_guard<std::mutex> lock(s_instancesMutex);
		if (s_shutdownPrepared.load()) {
			return;
		}

		for (PluginSource *const source : s_instances) {
			obs_source_t *const reference = obs_source_get_ref(source->m_source);
			if (reference) {
				sources.push_back(reference);
			}
		}
	}

	for (obs_source_t *const obsSource : sources) {
		PluginSource *const source = fromSource(obsSource);
		if (source && source->m_protocol != StreamProtocol::Pull && !s_shutdownPrepared.load()) {
			source->stopReceiver();
			source->startReceiver();
		}

		obs_source_release(obsSource);
	}
}

std::vector<std::pair<std::string, uint64_t>> PluginSource::getBitrates() {
	std::lock_guard<std::mutex> lock(s_instancesMutex);
	std::vector<std::pair<std::string, uint64_t>> bitrates;
	bitrates.reserve(s_instances.size());

	for (const auto source : s_instances) {
		const obs_source *obsSource = source->getSource();
		const char *name = obsSource ? obs_source_get_name(obsSource) : nullptr;
		bitrates.emplace_back(name ? name : "", source->getBitrate());
	}

	return bitrates;
}

PluginSource::PluginSource(obs_data_t *settings, obs_source_t *source) : m_source(source) {
	// This source is latency-sensitive. OBS's default async queue can retain
	// several decoded frames before presenting them, which is visible as a
	// black-screen delay during stream startup and scene switching.
	obs_source_set_async_unbuffered(m_source, true);

	for (const AVCodecID codecId : c_videoCodecs) {
		m_decoderInfos.emplace(codecId, findDecoders(codecId));
	}

	for (const AVCodecID codecId : c_audioCodecs) {
		m_decoderInfos.emplace(codecId, findDecoders(codecId));
	}

	(void)readSettings(settings, this);
	if (m_protocol != StreamProtocol::Pull) {
		obs_data_set_string(settings, "StreamUrl", "");
	}

	{
		std::lock_guard<std::mutex> lock(s_instancesMutex);
		s_instances.insert(this);
	}

	if (!s_shutdownPrepared.load()) {
		if (QObject *const app = QCoreApplication::instance()) {
			obs_weak_source_t *const weakSource = obs_source_get_weak_source(m_source);
			QMetaObject::invokeMethod(
				app,
				[weakSource]() {
					obs_source_t *const obsSource = obs_weak_source_get_source(weakSource);
					obs_weak_source_release(weakSource);
					if (!obsSource) {
						return;
					}

					PluginSource *const pluginSource = fromSource(obsSource);
					if (pluginSource) {
						const std::lock_guard<std::recursive_mutex> lock(
							pluginSource->m_lifetime->mutex);
						if (pluginSource->m_lifetime->alive && !pluginSource->m_running &&
						    !s_shutdownPrepared.load()) {
							pluginSource->startReceiver();
						}
					}

					obs_source_release(obsSource);
				},
				Qt::QueuedConnection);
		}
	}
}

PluginSource::~PluginSource() {
	{
		std::lock_guard<std::mutex> lock(s_instancesMutex);
		s_instances.erase(this);
	}

	{
		std::lock_guard<std::recursive_mutex> lock(m_lifetime->mutex);
		m_lifetime->alive = false;
		m_destroying = true;
	}

	stopReceiver();
}

obs_source_t *PluginSource::getSource() const {
	return m_source;
}

uint64_t PluginSource::getBitrate() const {
	std::lock_guard<std::mutex> lock(m_frameReceiverMutex);
	if (!m_frameReceiver) {
		return 0;
	}

	return m_frameReceiver->getBitrate();
}

AVCodecID PluginSource::videoCodec() const {
	std::lock_guard<std::mutex> lock(m_frameReceiverMutex);
	if (!m_frameReceiver) {
		return AV_CODEC_ID_NONE;
	}

	return static_cast<AVCodecID>(m_frameReceiver->videoCodec());
}

bool PluginSource::active() const {
	std::lock_guard<std::mutex> lock(m_frameReceiverMutex);
	if (!m_frameReceiver) {
		return false;
	}

	return m_frameReceiver->active();
}

std::vector<std::string> PluginSource::sourceNames() {
	std::lock_guard<std::mutex> lock(s_instancesMutex);
	std::vector<std::string> names;
	names.reserve(s_instances.size());

	for (const PluginSource *source : s_instances) {
		const char *name = obs_source_get_name(source->m_source);
		if (name && *name) {
			names.emplace_back(name);
		}
	}

	std::ranges::sort(names);
	return names;
}

std::optional<uint64_t> PluginSource::bitrateForName(const std::string &name) {
	std::lock_guard<std::mutex> lock(s_instancesMutex);
	for (const PluginSource *source : s_instances) {
		const char *sourceName = obs_source_get_name(source->m_source);
		if (sourceName && name == sourceName) {
			return source->getBitrate();
		}
	}

	return std::nullopt;
}

std::optional<PluginSource::StreamStats> PluginSource::statsForName(const std::string &name) {
	std::lock_guard<std::mutex> lock(s_instancesMutex);
	for (const PluginSource *source : s_instances) {
		const char *sourceName = obs_source_get_name(source->m_source);
		if (!sourceName || name != sourceName) {
			continue;
		}

		const uint64_t packed = source->m_videoSize.load(std::memory_order_relaxed);
		StreamStats stats;
		stats.bitrate = source->getBitrate();
		stats.codec = source->videoCodec();
		stats.width = static_cast<uint32_t>(packed >> 32);
		stats.height = static_cast<uint32_t>(packed);
		return stats;
	}

	return std::nullopt;
}

uint32_t PluginSource::width() const {
	return static_cast<uint32_t>(m_videoSize.load() >> 32);
}

uint32_t PluginSource::height() const {
	return static_cast<uint32_t>(m_videoSize.load());
}

bool PluginSource::readSettings(obs_data_t *settings, PluginSource *source) {
	const char *protocolString = obs_data_get_string(settings, "Protocol");
	const std::optional protocolOpt = magic_enum::enum_cast<StreamProtocol>(protocolString);
	if (!protocolOpt.has_value()) {
		obs_log(LOG_ERROR, "Invalid protocol %s", protocolString);
		return false;
	}

	std::map<AVCodecID, const AVCodec *> selectedCodecs;
	for (const auto &[codecId, decoders] : source->m_decoderInfos) {
		if (decoders.empty()) {
			continue;
		}

		const char *selectedName = obs_data_get_string(settings, avcodec_get_name(codecId));
		const DecoderInfo *selectedDecoder = nullptr;
		for (const DecoderInfo &decoder : decoders) {
			if (decoder.name == selectedName) {
				selectedDecoder = &decoder;
				break;
			}
		}

		if (!selectedDecoder) {
			if (selectedName[0] != '\0') {
				obs_log(LOG_WARNING, "Decoder '%s' for codec '%s' is unavailable; using '%s'",
					selectedName, avcodec_get_name(codecId), decoders.front().name.c_str());
			}
			selectedDecoder = &decoders.front();
		}

		selectedCodecs.emplace(codecId, selectedDecoder->codec);
	}

	const std::string streamId = obs_data_get_string(settings, "StreamId");

	if (streamId.find_first_of("&#?% \t\r\n\v\f") != std::string::npos) {
		obs_log(LOG_ERROR, "Invalid stream ID");
		return false;
	}

	source->m_protocol = protocolOpt.value();
	source->m_streamId = streamId;
	source->m_forceSoftwareVideoDecoder = obs_data_get_bool(settings, "ForceSoftwareVideoDecoder");
	const int64_t configuredLatency = obs_data_get_int(settings, "SrtLatency");
	source->m_srtLatencyMs = configuredLatency > 0 ? std::clamp(static_cast<int>(configuredLatency),
								    c_minSrtLatencyMs, c_maxSrtLatencyMs)
						       : c_defaultSrtLatencyMs;
	if (protocolOpt.value() == StreamProtocol::Pull) {
		source->m_streamUrl = obs_data_get_string(settings, "StreamUrl");
	}
	source->m_selectedCodecs = std::move(selectedCodecs);

	return true;
}

std::string PluginSource::generateStreamId() {
	const QUuid uuid = QUuid::createUuid();
	const std::string uuidStr = obs_helpers::toStdString(uuid.toString());

	return uuidStr.substr(1, uuidStr.size() - 2);
}

void PluginSource::deleteOnOwningThread(QObject *object) {
	if (!object) {
		return;
	}

	if (object->thread() == QThread::currentThread()) {
		delete object;
		return;
	}

	// Never use BlockingQueuedConnection here: OBS calls OnDestroy() from
	// tiny_tubular_task_thread while the Qt main thread is blocked inside
	// obs_wait_for_destroy_queue() (e.g., during scene collection switch/import).
	QMetaObject::invokeMethod(object, [object]() { delete object; }, Qt::QueuedConnection);
}

void PluginSource::copySettingToClipboard(const char *key) const {
	obs_data_t *settings = obs_source_get_settings(m_source);
	QGuiApplication::clipboard()->setText(QString::fromUtf8(obs_data_get_string(settings, key)));
	obs_data_release(settings);
}

bool PluginSource::onCopyStreamIdClicked(obs_properties_t *, obs_property_t *, void *data) {
	static_cast<PluginSource *>(data)->copySettingToClipboard("StreamId");
	return false;
}

bool PluginSource::onCopyStreamUrlClicked(obs_properties_t *, obs_property_t *, void *data) {
	static_cast<PluginSource *>(data)->copySettingToClipboard("StreamUrl");
	return false;
}

bool PluginSource::onOpenConnectionSettingsClicked(obs_properties_t *, obs_property_t *, void *) {
	if (PluginFrontend::isRunning()) {
		PluginFrontend::get()->showSettingsWindow();
	}

	return false;
}

bool PluginSource::onRetryConnectionClicked(obs_properties_t *, obs_property_t *, void *data) {
	PluginSource *const source = static_cast<PluginSource *>(data);
	const std::lock_guard<std::recursive_mutex> lock(source->m_lifetime->mutex);
	if (source->m_lifetime->alive && !source->m_running && !s_shutdownPrepared.load()) {
		source->startReceiver();
	}

	return false;
}

void PluginSource::attachAppQrCodes(const QString &larixLink, const QString &moblinLink, const QString &irlProLink,
				    const bool show) {
	const QLabel *streamUrlLabel = nullptr;
	for (QWidget *top : QApplication::topLevelWidgets()) {
		for (const QLabel *label : top->findChildren<QLabel *>()) {
			if (label->objectName().startsWith(QLatin1String(c_qrNamePrefix))) {
				continue;
			}
			if (label->text() == QStringLiteral("Stream URL")) {
				streamUrlLabel = label;
				break;
			}
		}
		if (streamUrlLabel) {
			break;
		}
	}
	if (!streamUrlLabel) {
		return;
	}

	QWidget *container = streamUrlLabel->parentWidget();
	auto *layout = container ? qobject_cast<QFormLayout *>(container->layout()) : nullptr;
	if (!layout) {
		return;
	}

	for (int row = layout->rowCount() - 1; row >= 0; --row) {
		const QLayoutItem *field = layout->itemAt(row, QFormLayout::FieldRole);
		const QLayoutItem *spanning = layout->itemAt(row, QFormLayout::SpanningRole);
		QWidget *widget = spanning && spanning->widget() ? spanning->widget() : nullptr;
		if (!widget && field) {
			widget = field->widget();
		}
		if (!widget || dynamic_cast<AppQrRow *>(widget) != nullptr) {
			continue;
		}

		const QString name = widget->objectName();
		const bool stackedQr = name.startsWith(QLatin1String(c_qrNamePrefix));
		if (name == QLatin1String("pluginSourceLarixQr") || stackedQr) {
			layout->removeRow(row);
		}
	}

	int streamUrlRow = -1;
	for (int row = 0; row < layout->rowCount(); ++row) {
		QLayoutItem *item = layout->itemAt(row, QFormLayout::LabelRole);
		if (item && item->widget() == streamUrlLabel) {
			streamUrlRow = row;
			break;
		}
	}
	if (streamUrlRow < 0) {
		return;
	}

	AppQrRow *rowWidget = dynamic_cast<AppQrRow *>(
		container->findChild<QWidget *>(QLatin1String("pluginSourceQrRow"), Qt::FindDirectChildrenOnly));

	if (!show) {
		if (rowWidget) {
			rowWidget->hide();
		}
		return;
	}

	if (!rowWidget) {
		rowWidget = new AppQrRow(container);
		const int insertAt = std::min(streamUrlRow + 2, layout->rowCount());
		layout->insertRow(insertAt, rowWidget);
	}

	rowWidget->setLinks(larixLink, moblinLink, irlProLink);
	rowWidget->show();
}

void PluginSource::scheduleAppQrCodes(const bool show) const {
	const QUrl streamUrl(obs_helpers::fromStdString(m_streamUrl));
	QString connectionError;
	{
		std::lock_guard<std::mutex> lock(m_connectionErrorMutex);
		connectionError = m_connectionError;
	}

	const bool showCodes = show && m_protocol != StreamProtocol::Pull && connectionError.isEmpty() &&
			       streamUrl.isValid() && !streamUrl.scheme().isEmpty() && !streamUrl.host().isEmpty();
	const QString larix = showCodes ? larixLink() : QString();
	const QString moblin = showCodes ? moblinLink() : QString();
	const QString irlPro = showCodes ? irlProLink() : QString();

	QTimer::singleShot(0, QCoreApplication::instance(), [larix, moblin, irlPro, showCodes]() {
		PluginSource::attachAppQrCodes(larix, moblin, irlPro, showCodes);
	});
}

template<typename... Args> auto PluginSource::guarded(void (PluginSource::*method)(Args...)) {
	return [this, lifetime = m_lifetime, generation = m_lifetime->generation, method](Args... args) {
		const std::lock_guard<std::recursive_mutex> lock(lifetime->mutex);
		if (lifetime->alive && lifetime->generation == generation) {
			(this->*method)(args...);
		}
	};
}

template<typename Handler> void PluginSource::connectHandlerSignals(Handler *handler) {
	QObject::connect(handler, &Handler::streamReady, handler, guarded(&PluginSource::onStreamReady));
	QObject::connect(handler, &Handler::streamAvailable, handler, guarded(&PluginSource::onStreamAvailable));
	QObject::connect(handler, &Handler::streamUnavailable, handler, guarded(&PluginSource::onStreamUnavailable));
	QObject::connect(handler, &Handler::streamStopped, handler, guarded(&PluginSource::onStreamStopped));
	QObject::connect(handler, &Handler::streamError, handler, guarded(&PluginSource::onStreamError));
}

void PluginSource::startReceiver() {
	const std::lock_guard<std::recursive_mutex> lifetimeLock(m_lifetime->mutex);
	if (!m_lifetime->alive || m_running) {
		return;
	}

	setConnectionError({});

	if (m_protocol != StreamProtocol::Pull) {
		clearGeneratedStreamUrl();
	}

	if (m_protocol == StreamProtocol::Pull) {
		if (!MediamtxManager::supportedPullUrl(QString::fromStdString(m_streamUrl))) {
			return;
		}

		m_running = true;
		const uint64_t generation = ++m_lifetime->generation;
		obs_log(LOG_INFO, "Starting pull source '%s'", m_streamId.c_str());

		QObject *const app = QCoreApplication::instance();
		if (app && app->thread() != QThread::currentThread()) {
			obs_weak_source_t *const weakSource = obs_source_get_weak_source(m_source);
			QMetaObject::invokeMethod(
				app,
				[weakSource, generation]() {
					obs_source_t *const obsSource = obs_weak_source_get_source(weakSource);
					obs_weak_source_release(weakSource);

					if (!obsSource) {
						return;
					}

					PluginSource *const source = fromSource(obsSource);
					if (source) {
						const std::lock_guard<std::recursive_mutex> lock(
							source->m_lifetime->mutex);
						if (source->m_lifetime->alive &&
						    source->m_lifetime->generation == generation &&
						    source->m_running && source->m_protocol == StreamProtocol::Pull &&
						    !source->m_streamHandler) {
							source->startStreamHandler();
						}
					}

					obs_source_release(obsSource);
				},
				Qt::QueuedConnection);
		} else {
			startStreamHandler();
		}
		return;
	}

	QString method = QStringLiteral("upnp");
	obs_data_t *const settings = PluginFrontend::acquireSettingsObject();
	if (obs_data_has_user_value(settings, "connectionMethod")) {
		method = QString::fromUtf8(obs_data_get_string(settings, "connectionMethod"));
	} else if (!PortForwarder::isForwardingPossible()) {
		method = QStringLiteral("relay");
	}

	obs_data_release(settings);

	if (method == QStringLiteral("upnp")) {
		m_connectionHandler = new UpnpConnectionHandler();
	} else if (method == QStringLiteral("relay")) {
		m_connectionHandler = new RelayConnectionHandler();
	} else {
		const QString error =
			method == QStringLiteral("port_forwarding")
				? QStringLiteral(
					  "Manual port forwarding is not available yet. Choose UPnP or configure a relay server in the plugin settings.")
				: QStringLiteral("Choose a connection method in the plugin settings.");
		obs_log(LOG_WARNING, "%s", qUtf8Printable(error));
		setConnectionError(error);
		return;
	}

	m_running = true;
	const uint64_t generation = ++m_lifetime->generation;
	const std::shared_ptr<Lifetime> lifetime = m_lifetime;
	ConnectionHandler *const handler = m_connectionHandler;
	connectHandlerSignals(handler);
	const std::string streamIdCopy = m_streamId;
	const StreamProtocol protocolCopy = m_protocol;
	handler->moveToThread(QCoreApplication::instance()->thread());
	QMetaObject::invokeMethod(
		handler,
		[lifetime, handler, generation, streamIdCopy, protocolCopy]() {
			bool shouldStart = false;
			{
				const std::lock_guard<std::recursive_mutex> lock(lifetime->mutex);
				shouldStart = lifetime->alive && lifetime->generation == generation;
			}
			if (shouldStart) {
				handler->start(streamIdCopy, protocolCopy);
			}
		},
		Qt::QueuedConnection);
}

void PluginSource::startStreamHandler() {
	const std::lock_guard<std::recursive_mutex> lifetimeLock(m_lifetime->mutex);
	destroyStreamHandler();
	++m_lifetime->generation;
	m_streamHandler = new MediamtxStreamHandler();
	m_streamHandlerStreamId = m_streamId;
	connectHandlerSignals(m_streamHandler);
	m_streamHandler->start(m_streamId, m_protocol, m_streamUrl, 0);
}

void PluginSource::onStreamReady(const QString &streamId, const QString &publishUrl) {
	if (!m_running || streamId != obs_helpers::fromStdString(m_streamId)) {
		return;
	}

	if (m_protocol != StreamProtocol::Pull) {
		const QUrl url(publishUrl);
		if (!url.isValid() || url.scheme().isEmpty() || url.host().isEmpty()) {
			onStreamError(streamId, QStringLiteral("The connection returned an invalid stream URL."));
			return;
		}
	}

	m_streamUrl = obs_helpers::toStdString(publishUrl);
	setConnectionError({});
	updateProperties();
}

void PluginSource::onStreamAvailable(const QString &streamId) {
	if (m_running && streamId == obs_helpers::fromStdString(m_streamId)) {
		startFrameReceiver();
	}
}

void PluginSource::onStreamUnavailable(const QString &streamId) {
	if (streamId == obs_helpers::fromStdString(m_streamId)) {
		stopFrameReceiver();
	}
}

void PluginSource::onStreamStopped(const QString &streamId) {
	obs_log(LOG_INFO, "stream handler stopped for '%s'", qUtf8Printable(streamId));
	if (streamId == obs_helpers::fromStdString(m_streamId)) {
		stopFrameReceiver();
	}
}

void PluginSource::onStreamError(const QString &streamId, const QString &error) {
	obs_log(LOG_ERROR, "stream handler error for '%s': %s", qUtf8Printable(streamId), qUtf8Printable(error));

	QObject *const handler = m_connectionHandler ? static_cast<QObject *>(m_connectionHandler)
						     : static_cast<QObject *>(m_streamHandler);
	if (m_running && streamId == obs_helpers::fromStdString(m_streamId) && handler) {
		if (m_protocol != StreamProtocol::Pull) {
			clearGeneratedStreamUrl();
		}

		setConnectionError(error);
		const std::shared_ptr<Lifetime> lifetime = m_lifetime;
		const uint64_t generation = m_lifetime->generation;
		QMetaObject::invokeMethod(
			handler,
			[this, lifetime, generation, streamId] {
				const std::lock_guard<std::recursive_mutex> lock(lifetime->mutex);
				if (lifetime->alive && lifetime->generation == generation && m_running &&
				    streamId == obs_helpers::fromStdString(m_streamId)) {
					stopReceiver();
					obs_source_update_properties(m_source);
				}
			},
			Qt::QueuedConnection);
	}
}

void PluginSource::clearGeneratedStreamUrl() {
	m_streamUrl.clear();
	obs_data_t *const settings = obs_source_get_settings(m_source);
	obs_data_set_string(settings, "StreamUrl", "");
	obs_data_release(settings);
	scheduleAppQrCodes(false);
	obs_source_update_properties(m_source);
}

void PluginSource::setConnectionError(const QString &error) {
	{
		std::lock_guard<std::mutex> lock(m_connectionErrorMutex);
		if (m_connectionError == error) {
			return;
		}

		m_connectionError = error;
	}

	obs_source_update_properties(m_source);
}

QString PluginSource::larixLink() const {
	return connectionLink(QStringLiteral("larix"));
}

QString PluginSource::irlProLink() const {
	return connectionLink(QStringLiteral("irlpro"));
}

QString PluginSource::connectionLink(const QString &scheme) const {
	QString url = obs_helpers::fromStdString(m_streamUrl);
	QString srtStreamId;
	if (m_protocol == StreamProtocol::SRT) {
		const qsizetype query = url.indexOf(QLatin1Char('?'));
		if (query >= 0) {
			srtStreamId = QUrlQuery(url.mid(query + 1))
					      .queryItemValue(QStringLiteral("streamid"), QUrl::FullyDecoded);
			url.truncate(query);
		}
	} else if (m_protocol == StreamProtocol::SRTLA) {
		srtStreamId = obs_helpers::fromStdString(m_streamId);
	}

	const char *sourceName = obs_source_get_name(m_source);
	return obs_helpers::makeLarixLink(QString::fromUtf8(sourceName ? sourceName : ""), url, srtStreamId,
					  m_srtLatencyMs, c_qrKeyframeIntervalSec, scheme);
}

QString PluginSource::moblinLink() const {
	QString url = obs_helpers::fromStdString(m_streamUrl);
	if (m_protocol == StreamProtocol::SRTLA && !url.isEmpty() && !url.contains(QLatin1Char('?'))) {
		url += QStringLiteral("?streamid=") + obs_helpers::fromStdString(m_streamId);
	}

	const char *sourceName = obs_source_get_name(m_source);
	QJsonObject stream;
	stream["name"] = QString::fromUtf8(sourceName ? sourceName : "");
	stream["url"] = url;
	stream["selected"] = true;

	QJsonObject video;
	video["maxKeyFrameInterval"] = c_qrKeyframeIntervalSec;
	video["bFrames"] = false;
	stream["video"] = video;

	if (m_protocol == StreamProtocol::SRT || m_protocol == StreamProtocol::SRTLA) {
		QJsonObject srt;
		srt["latency"] = m_srtLatencyMs;
		stream["srt"] = srt;
	}

	QJsonArray streams;
	streams.append(stream);
	QJsonObject root;
	root["streams"] = streams;
	const QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Compact);
	return QStringLiteral("moblin://?") + QString::fromUtf8(QUrl::toPercentEncoding(QString::fromUtf8(json)));
}

void PluginSource::updateProperties() const {
	obs_data_t *settings = obs_source_get_settings(m_source);
	obs_data_set_string(settings, "StreamUrl", m_streamUrl.c_str());
	obs_data_set_string(settings, "StreamId", m_streamId.c_str());
	obs_data_set_string(settings, "Protocol", magic_enum::enum_name(m_protocol).data());

	obs_source_update(m_source, settings);
	obs_data_release(settings);
	obs_source_update_properties(m_source);
}

void PluginSource::startFrameReceiver() {
	std::lock_guard<std::mutex> lock(m_frameReceiverMutex);
	if (m_frameReceiver) {
		return;
	}

	const std::optional<SrtReadSource> remote = m_connectionHandler ? m_connectionHandler->remoteSrtSource()
									: std::nullopt;

	if (remote) {
		obs_log(LOG_INFO, "reading relay stream from %s:%u as %s", remote->host.c_str(), remote->port,
			remote->streamId.c_str());
		m_frameReceiver = new SRT_FrameReceiver(remote->port, remote->streamId, m_selectedCodecs, remote->host);
	} else if (m_protocol == StreamProtocol::SRTLA) {
		const uint16_t port = m_connectionHandler ? m_connectionHandler->localSrtPort() : 0;
		if (port == 0) {
			obs_log(LOG_ERROR, "SRTLA reader has no local SRT port");
			return;
		}

		obs_log(LOG_INFO, "reading SRTLA from 127.0.0.1:%u as %s-client", port, m_streamId.c_str());
		m_frameReceiver = new SRT_FrameReceiver(port, std::format("{}-client", m_streamId), m_selectedCodecs);
	} else {
		const QString mediaPath = m_protocol == StreamProtocol::RTMP
						  ? QStringLiteral("app/") + obs_helpers::fromStdString(m_streamId)
						  : obs_helpers::fromStdString(m_streamId);
		const std::string encodedPath = QUrl::toPercentEncoding(mediaPath, "/").toStdString();
		m_frameReceiver = new SRT_FrameReceiver(c_rtspPort, encodedPath, m_selectedCodecs, "127.0.0.1",
							SRT_FrameReceiver::Transport::RTSP);
	}

	m_frameReceiver->connectReceiver(
		[this](const obs_source_frame &frame) {
			const uint64_t packed = (static_cast<uint64_t>(frame.width) << 32) | frame.height;
			if (m_videoSize.load() != packed) {
				m_videoSize.store(packed, std::memory_order_relaxed);
			}
			obs_source_output_video(m_source, &frame);
		},
		[this](const obs_source_audio &audio) { obs_source_output_audio(m_source, &audio); },
		m_forceSoftwareVideoDecoder);
}

void PluginSource::stopFrameReceiver() {
	SRT_FrameReceiver *receiver = nullptr;
	{
		std::lock_guard<std::mutex> lock(m_frameReceiverMutex);
		receiver = m_frameReceiver;
		m_frameReceiver = nullptr;
	}
	delete receiver;
}

// Callers hold m_lifetime->mutex and have already bumped the generation, which disables the handler's slots.
void PluginSource::destroyConnectionHandler() {
	ConnectionHandler *const handler = std::exchange(m_connectionHandler, nullptr);
	if (handler) {
		deleteOnOwningThread(handler);
	}
}

// Same locking contract as destroyConnectionHandler().
void PluginSource::destroyStreamHandler() {
	StreamHandler *const streamHandler = std::exchange(m_streamHandler, nullptr);
	if (!streamHandler) {
		return;
	}
	const std::string streamId = m_streamHandlerStreamId.empty() ? m_streamId : m_streamHandlerStreamId;
	m_streamHandlerStreamId.clear();

	if (streamHandler->thread() == QThread::currentThread()) {
		streamHandler->stop(streamId);
		delete streamHandler;
		return;
	}

	QMetaObject::invokeMethod(
		streamHandler,
		[streamHandler, streamId]() {
			streamHandler->stop(streamId);
			delete streamHandler;
		},
		Qt::QueuedConnection);
}

void PluginSource::stopReceiver() {
	bool clearUrl = false;
	{
		const std::lock_guard<std::recursive_mutex> lock(m_lifetime->mutex);
		if (!m_running) {
			return;
		}

		m_running = false;
		++m_lifetime->generation;
		clearUrl = m_protocol != StreamProtocol::Pull && !m_destroying;
		if (clearUrl) {
			clearGeneratedStreamUrl();
		}
		destroyConnectionHandler();
		destroyStreamHandler();
	}

	stopFrameReceiver();
}

void PluginSource::prepareInstanceForShutdown() {
	stopReceiver();
}

const char *PluginSource::OnGetName(void *) {
	static const QByteArray name = QByteArray(PLUGIN_DISPLAY_NAME) + " Source";
	return name.constData();
}

void *PluginSource::OnCreate(obs_data_t *settings, obs_source_t *source) {
	return new PluginSource(settings, source);
}

void PluginSource::OnDestroy(void *data) {
	delete static_cast<PluginSource *>(data);
}

uint32_t PluginSource::OnGetWidth(void *data) {
	return static_cast<PluginSource *>(data)->width();
}

uint32_t PluginSource::OnGetHeight(void *data) {
	return static_cast<PluginSource *>(data)->height();
}

obs_properties_t *PluginSource::OnGetProperties(void *data) {
	PluginSource *source = static_cast<PluginSource *>(data);
	obs_properties_t *props = obs_properties_create();
	QString connectionError;
	{
		std::lock_guard<std::mutex> lock(source->m_connectionErrorMutex);
		connectionError = source->m_connectionError;
	}

	obs_property_t *protocolList = obs_properties_add_list(props, "Protocol", "Select Protocol",
							       OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_t *streamId = obs_properties_add_text(props, "StreamId", "Stream ID", OBS_TEXT_DEFAULT);
	obs_property_set_enabled(streamId, false);

	obs_properties_add_button2(props, "CopyStreamId", "Copy", &PluginSource::onCopyStreamIdClicked, source);

	obs_property_t *streamUrl = obs_properties_add_text(props, "StreamUrl", "Stream URL", OBS_TEXT_DEFAULT);
	obs_property_set_enabled(streamUrl, source->m_protocol == StreamProtocol::Pull);
	if (!connectionError.isEmpty()) {
		obs_property_t *const error = obs_properties_add_text(props, "ConnectionError",
								      qUtf8Printable(connectionError), OBS_TEXT_INFO);
		obs_property_text_set_info_type(error, OBS_TEXT_INFO_ERROR);
		obs_properties_add_button2(props, "ConnectionSettings", "Open Connection Settings",
					   &PluginSource::onOpenConnectionSettingsClicked, source);
		if (!source->m_running && !s_shutdownPrepared.load()) {
			obs_properties_add_button2(props, "RetryConnection", "Retry Connection",
						   &PluginSource::onRetryConnectionClicked, source);
		}
	}

	obs_properties_add_button2(props, "CopyStreamUrl", "Copy", &PluginSource::onCopyStreamUrlClicked, source);

	obs_property_t *const urlRequired =
		obs_properties_add_text(props, "PullUrlRequired", "Enter a valid supported stream URL", OBS_TEXT_INFO);
	obs_property_set_visible(
		urlRequired, source->m_protocol == StreamProtocol::Pull &&
				     !MediamtxManager::supportedPullUrl(QString::fromStdString(source->m_streamUrl)));
	obs_property_set_modified_callback2(protocolList, updatePullProperties, source);
	obs_property_set_modified_callback2(streamUrl, updatePullProperties, source);

	source->scheduleAppQrCodes(source->m_protocol != StreamProtocol::Pull);

	obs_property_list_add_string(protocolList, "SRTLA", "SRTLA");
	obs_property_list_add_string(protocolList, "SRT", "SRT");
	obs_property_list_add_string(protocolList, "WebRTC", "WebRTC");
	obs_property_list_add_string(protocolList, "MoQ", "MoQ");
	obs_property_list_add_string(protocolList, "RTSP", "RTSP");
	obs_property_list_add_string(protocolList, "RTMP", "RTMP");
	obs_property_list_add_string(protocolList, "MPEG-TS", "MPEGTS");
	obs_property_list_add_string(protocolList, "RTP", "RTP");
	obs_property_list_add_string(protocolList, "Stream Pull", "Pull");

	obs_properties_t *advanced = obs_properties_create();
	obs_properties_add_int(advanced, "SrtLatency", "SRT Latency (ms)", c_minSrtLatencyMs, c_maxSrtLatencyMs, 50);
	obs_properties_add_bool(advanced, "ForceSoftwareVideoDecoder", "Force software video decoding");

	obs_properties_t *videoCodecs = obs_properties_create();
	for (const AVCodecID codecId : c_videoCodecs) {
		const auto decoderIt = source->m_decoderInfos.find(codecId);
		if (decoderIt == source->m_decoderInfos.end()) {
			continue;
		}

		const char *codecName = avcodec_get_name(codecId);
		obs_property_t *videoCodecList = obs_properties_add_list(videoCodecs, codecName, codecName,
									 OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);

		for (const DecoderInfo &decoder : decoderIt->second) {
			obs_property_list_add_string(videoCodecList, decoder.name.c_str(), decoder.name.c_str());
		}
	}
	obs_properties_add_group(advanced, "VideoCodecs", "Video Codecs", OBS_GROUP_NORMAL, videoCodecs);

	obs_properties_t *audioCodecs = obs_properties_create();
	for (const AVCodecID codecId : c_audioCodecs) {
		const auto decoderIt = source->m_decoderInfos.find(codecId);
		if (decoderIt == source->m_decoderInfos.end()) {
			continue;
		}

		const char *codecName = avcodec_get_name(codecId);
		obs_property_t *audioCodecList = obs_properties_add_list(audioCodecs, codecName, codecName,
									 OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);

		for (const DecoderInfo &decoder : decoderIt->second) {
			obs_property_list_add_string(audioCodecList, decoder.name.c_str(), decoder.name.c_str());
		}
	}
	obs_properties_add_group(advanced, "AudioCodecs", "Audio Codecs", OBS_GROUP_NORMAL, audioCodecs);

	obs_properties_add_group(props, "AdvancedOptions", "Advanced Options", OBS_GROUP_NORMAL, advanced);

	return props;
}

void PluginSource::OnGetDefaults(obs_data_t *settings) {
	obs_data_set_default_string(settings, "Protocol", "SRTLA");
	obs_data_set_default_string(settings, "StreamId", generateStreamId().c_str());
	obs_data_set_default_string(settings, "StreamUrl", "");
	obs_data_set_default_int(settings, "SrtLatency", c_defaultSrtLatencyMs);
	obs_data_set_default_bool(settings, "ForceSoftwareVideoDecoder", false);
}

void PluginSource::OnUpdate(void *data, obs_data_t *settings) {
	PluginSource *source = static_cast<PluginSource *>(data);
	bool shouldRestart = false;
	std::string newUrl;
	StreamProtocol newProtocol{};

	{
		const std::lock_guard<std::recursive_mutex> lock(source->m_lifetime->mutex);
		const StreamProtocol previousProtocol = source->m_protocol;
		const std::string previousStreamId = source->m_streamId;
		const std::string previousUrl = source->m_streamUrl;
		const int previousSrtLatencyMs = source->m_srtLatencyMs;
		const bool previousSoftwareOnly = source->m_forceSoftwareVideoDecoder;
		const std::map<AVCodecID, const AVCodec *> previousCodecs = source->m_selectedCodecs;

		if (!readSettings(settings, source)) {
			obs_data_set_string(settings, "Protocol", magic_enum::enum_name(previousProtocol).data());
			obs_data_set_string(settings, "StreamUrl", previousUrl.c_str());
			return;
		}

		newUrl = source->m_protocol == StreamProtocol::Pull ? obs_data_get_string(settings, "StreamUrl") : "";

		if (source->m_protocol == previousProtocol && source->m_streamId == previousStreamId &&
		    source->m_selectedCodecs == previousCodecs &&
		    source->m_forceSoftwareVideoDecoder == previousSoftwareOnly &&
		    (source->m_protocol != StreamProtocol::Pull || newUrl == previousUrl)) {
			if (source->m_srtLatencyMs != previousSrtLatencyMs) {
				source->scheduleAppQrCodes(source->m_protocol != StreamProtocol::Pull);
			}
			return;
		}

		newProtocol = source->m_protocol;
		shouldRestart = true;
	}

	if (!shouldRestart) {
		return;
	}

	source->stopReceiver();

	{
		const std::lock_guard<std::recursive_mutex> lock(source->m_lifetime->mutex);
		source->m_streamUrl = newUrl;

		obs_log(LOG_INFO, "Source protocol setting: '%s' (%d)", magic_enum::enum_name(newProtocol).data(),
			static_cast<int>(newProtocol));

		if (!s_shutdownPrepared.load()) {
			source->startReceiver();
		}
	}
}

void PluginSource::OnActivate(void *data) {
	PluginSource *source = static_cast<PluginSource *>(data);
	source->m_activated = true;
}

void PluginSource::OnDeactivate(void *data) {
	PluginSource *source = static_cast<PluginSource *>(data);
	source->m_activated = false;
}
