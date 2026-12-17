#include <ObsControlRelay.h>

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QUuid>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <utility>

bool ObsControlRelay::hasControlChar(const QByteArray &value) {
	return std::any_of(value.cbegin(), value.cend(), [](const char ch) {
		const unsigned char byte = static_cast<unsigned char>(ch);
		return byte < c_asciiMinPrintable || byte == c_asciiDel;
	});
}

ObsControlRelay::~ObsControlRelay() {
	stop();
}

bool ObsControlRelay::start(const std::filesystem::path &certificate, const std::filesystem::path &key,
			    const uint16_t port, Authorize authorize) {
	if (m_server || !authorize) {
		return false;
	}

	m_authorize = std::move(authorize);
	{
		const std::lock_guard<std::mutex> lock(m_mutex);
		m_stopping = false;
	}
	m_server = std::make_unique<httplib::SSLServer>(certificate.string().c_str(), key.string().c_str());

	if (!m_server->is_valid()) {
		m_server.reset();
		return false;
	}

	m_server->new_task_queue = [] {
		return new httplib::ThreadPool(c_httpBaseThreads, c_httpMaxThreads);
	};
	m_server->set_socket_options([](const socket_t sock) {
		const int yes = 1;
#ifdef _WIN32
		setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof(yes));
#else
		setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif
	});
	m_server->set_tcp_nodelay(true);
	m_server->set_read_timeout(c_httpTimeoutSec, 0);
	m_server->set_write_timeout(c_httpTimeoutSec, 0);
	m_server->set_payload_max_length(c_maxPayloadBytes);
	m_server->set_websocket_ping_interval(c_wsPingIntervalSec);
	m_server->set_websocket_max_missed_pongs(c_wsMaxMissedPongs);
	m_server->set_pre_routing_handler([this](const httplib::Request &request, httplib::Response &response) {
		const bool isObsConnection = request.path == "/_relay/obs";

		if (!m_authorize(request, response, isObsConnection)) {
			return httplib::Server::HandlerResponse::Handled;
		}

		return httplib::Server::HandlerResponse::Unhandled;
	});
	m_server->WebSocket("/_relay/obs", [this](const httplib::Request &, httplib::ws::WebSocket &socket) {
		handleConnection(socket);
	});

	const httplib::Server::Handler handler = [this](const httplib::Request &request, httplib::Response &response) {
		forward(request, response);
	};

	for (const char *path : {"/getBitrates", "/getSceneList", "/streamState", "/getPluginSources"}) {
		m_server->Get(path, handler);
	}

	for (const char *path : {"/setActiveScene", "/startStream", "/stopStream"}) {
		m_server->Post(path, handler);
	}

	if (!m_server->bind_to_port("0.0.0.0", port)) {
		spdlog::error("Failed to bind OBS control relay on port {}", port);
		m_server.reset();
		return false;
	}

	m_thread = std::thread([this] { m_server->listen_after_bind(); });
	return true;
}

void ObsControlRelay::handleConnection(httplib::ws::WebSocket &socket) {
	bool accepted = false;

	{
		const std::lock_guard<std::mutex> lock(m_mutex);

		if (!m_stopping && m_socket == nullptr && m_activeWriters == 0) {
			m_socket = &socket;
			accepted = true;
		}
	}

	if (!accepted) {
		socket.close(httplib::ws::CloseStatus::PolicyViolation, "An OBS instance is already connected");
		return;
	}

	spdlog::info("OBS control connection established");
	socket.set_read_timeout(c_wsReadTimeoutSec);
	std::string message;

	while (true) {
		{
			const std::lock_guard<std::mutex> lock(m_mutex);
			if (m_stopping) {
				break;
			}
		}

		const httplib::ws::ReadResult result = socket.read(message);

		if (result == httplib::ws::ReadResult::Timeout) {
			continue;
		}

		if (result != httplib::ws::ReadResult::Text || message.size() > c_maxWsMessageBytes) {
			break;
		}

		handleResponse(message);
	}

	std::vector<std::shared_ptr<PendingRequest>> disconnected;
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		if (m_socket == &socket) {
			m_socket = nullptr;
		}
		disconnected = disconnectLocked();
		m_writersDrained.wait(lock, [this] { return m_activeWriters == 0; });
	}
	notifyAll(disconnected);

	spdlog::info("OBS control connection closed");
}

void ObsControlRelay::handleResponse(const std::string &message) {
	QJsonParseError error;
	const QByteArray raw = QByteArray::fromRawData(message.data(), static_cast<qsizetype>(message.size()));
	const QJsonDocument document = QJsonDocument::fromJson(raw, &error);

	if (error.error != QJsonParseError::NoError || !document.isObject()) {
		return;
	}

	const QJsonObject object = document.object();
	const QJsonValue id = object.value(QStringLiteral("id"));
	const QJsonValue status = object.value(QStringLiteral("status"));
	const QJsonValue body = object.value(QStringLiteral("body_base64"));
	const QJsonValue contentType = object.value(QStringLiteral("content_type"));

	if (object.value(QStringLiteral("type")) != QStringLiteral("response") || !id.isString() ||
	    !status.isDouble() || status.toDouble() != status.toInt() || status.toInt() < c_minHttpStatus ||
	    status.toInt() > c_maxHttpStatus || !body.isString() || !contentType.isString()) {
		return;
	}

	const QByteArray encoded = body.toString().toLatin1();
	const QByteArray::FromBase64Result decoded =
		QByteArray::fromBase64Encoding(encoded, QByteArray::AbortOnBase64DecodingErrors);
	const QByteArray type = contentType.toString().toUtf8();

	if (!decoded || static_cast<size_t>(decoded.decoded.size()) > c_maxPayloadBytes ||
	    static_cast<size_t>(type.size()) > c_maxContentTypeLength || hasControlChar(type)) {
		return;
	}

	std::shared_ptr<PendingRequest> target;
	{
		const std::lock_guard<std::mutex> lock(m_mutex);
		const std::map<std::string, std::shared_ptr<PendingRequest>>::iterator pending =
			m_pending.find(id.toString().toStdString());

		if (pending == m_pending.end() || pending->second->completed) {
			return;
		}

		target = pending->second;
		target->status = status.toInt();
		target->body.assign(decoded.decoded.constData(), static_cast<size_t>(decoded.decoded.size()));
		target->contentType.assign(type.constData(), static_cast<size_t>(type.size()));
		target->completed = true;
	}

	target->changed.notify_one();
}

void ObsControlRelay::forward(const httplib::Request &request, httplib::Response &response) {
	if (request.method != "GET" && request.method != "POST") {
		response.status = httplib::StatusCode::MethodNotAllowed_405;
		return;
	}

	const std::string id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
	const std::shared_ptr<PendingRequest> pending = std::make_shared<PendingRequest>();
	const QByteArray rawBody =
		QByteArray::fromRawData(request.body.data(), static_cast<qsizetype>(request.body.size()));
	QJsonObject message;
	message.insert(QStringLiteral("type"), QStringLiteral("request"));
	message.insert(QStringLiteral("id"), QString::fromStdString(id));
	message.insert(QStringLiteral("method"), QString::fromStdString(request.method));
	message.insert(QStringLiteral("target"), QString::fromStdString(request.target));
	message.insert(QStringLiteral("content_type"),
		       QString::fromStdString(request.get_header_value("Content-Type")));
	message.insert(QStringLiteral("body_base64"), QString::fromLatin1(rawBody.toBase64()));
	const QByteArray encodedBytes = QJsonDocument(message).toJson(QJsonDocument::Compact);
	const std::string encoded(encodedBytes.constData(), static_cast<size_t>(encodedBytes.size()));

	std::unique_lock<std::mutex> lock(m_mutex);

	if (m_stopping || m_socket == nullptr || m_pending.size() >= c_maxPendingRequests) {
		response.status = httplib::StatusCode::ServiceUnavailable_503;
		return;
	}

	httplib::ws::WebSocket *const socket = m_socket;
	m_pending.emplace(id, pending);
	++m_activeWriters;
	lock.unlock();

	const bool sent = socket->send(encoded);
	if (!sent) {
		socket->close(httplib::ws::CloseStatus::GoingAway, "Write failed");
	}

	lock.lock();
	if (--m_activeWriters == 0 && m_socket == nullptr) {
		m_writersDrained.notify_all();
	}

	if (!sent) {
		m_pending.erase(id);
		response.status = httplib::StatusCode::ServiceUnavailable_503;
		return;
	}

	if (!pending->changed.wait_for(lock, c_forwardTimeout, [&pending] { return pending->completed; })) {
		m_pending.erase(id);
		response.status = httplib::StatusCode::GatewayTimeout_504;
		return;
	}

	m_pending.erase(id);
	response.status = pending->status;
	response.body = std::move(pending->body);

	if (!pending->contentType.empty()) {
		response.set_header("Content-Type", pending->contentType);
	}
}

std::vector<std::shared_ptr<ObsControlRelay::PendingRequest>> ObsControlRelay::disconnectLocked() const {
	std::vector<std::shared_ptr<PendingRequest>> toNotify;
	toNotify.reserve(m_pending.size());
	for (const auto &[fst, snd] : m_pending) {
		if (!snd->completed) {
			snd->status = httplib::StatusCode::ServiceUnavailable_503;
			snd->completed = true;
			toNotify.push_back(snd);
		}
	}
	return toNotify;
}

void ObsControlRelay::notifyAll(const std::vector<std::shared_ptr<PendingRequest>> &requests) {
	for (const std::shared_ptr<PendingRequest> &request : requests) {
		request->changed.notify_one();
	}
}

void ObsControlRelay::stop() {
	httplib::ws::WebSocket *socketToClose = nullptr;
	std::vector<std::shared_ptr<PendingRequest>> disconnected;
	{
		const std::lock_guard<std::mutex> lock(m_mutex);
		m_stopping = true;
		socketToClose = m_socket;
		if (socketToClose != nullptr) {
			++m_activeWriters;
		}
		disconnected = disconnectLocked();
	}
	notifyAll(disconnected);

	if (socketToClose != nullptr) {
		socketToClose->close(httplib::ws::CloseStatus::GoingAway, "Relay shutting down");
		const std::lock_guard<std::mutex> lock(m_mutex);
		if (--m_activeWriters == 0 && m_socket == nullptr) {
			m_writersDrained.notify_all();
		}
	}

	if (m_server) {
		m_server->stop();
	}

	if (m_thread.joinable()) {
		m_thread.join();
	}

	m_server.reset();
}
