#include <MediamtxStreamHandler.h>

#include <obs-helpers.h>
#include <obs-module.h>
#include <plugin-support.h>

#include <QThread>

MediamtxManager *MediamtxStreamHandler::s_manager = nullptr;
bool MediamtxStreamHandler::s_shutdownPrepared = false;

MediamtxStreamHandler::MediamtxStreamHandler(QObject *parent) : StreamHandler(parent), m_manager(sharedManager()) {
	if (!m_manager) {
		return;
	}

	QObject::connect(m_manager, &MediamtxManager::serverError, this,
			 [this](const MediamtxManager::ServerError error) {
				 const QString message =
					 QStringLiteral("MediaMTX server error: %1").arg(static_cast<int>(error));
				 obs_log(LOG_ERROR, "%s", qUtf8Printable(message));
				 emit streamError(m_streamIdQ, message);
			 });
	QObject::connect(m_manager, &MediamtxManager::inputAdded, this,
			 [this](const QString &streamId, const QString &publishUrl) {
				 if (streamId != m_streamIdQ) {
					 return;
				 }
				 obs_log(LOG_INFO, "mediamtx input '%s' added", qUtf8Printable(streamId));
				 emit streamReady(streamId, publishUrl);
			 });
	QObject::connect(m_manager, &MediamtxManager::inputAvailable, this, [this](const QString &streamId) {
		if (streamId == m_streamIdQ) {
			emit streamAvailable(streamId);
		}
	});
	QObject::connect(m_manager, &MediamtxManager::inputUnavailable, this, [this](const QString &streamId) {
		if (streamId == m_streamIdQ) {
			emit streamUnavailable(streamId);
		}
	});
	QObject::connect(m_manager, &MediamtxManager::inputRemoved, this, [this](const QString &streamId) {
		if (streamId == m_streamIdQ) {
			emit streamStopped(streamId);
		}
	});
	QObject::connect(m_manager, &MediamtxManager::inputError, this,
			 [this](const QString &streamId, const QString &error) {
				 if (streamId == m_streamIdQ) {
					 obs_log(LOG_ERROR, "mediamtx input '%s' error: %s", qUtf8Printable(streamId),
						 qUtf8Printable(error));
					 emit streamError(streamId, error);
				 }
			 });
}

void MediamtxStreamHandler::start(const std::string &streamId, const StreamProtocol protocol,
				  const std::string &publicAddress, const uint16_t) {
	m_streamId = streamId;
	m_streamIdQ = obs_helpers::fromStdString(streamId);
	m_protocol = protocol;
	if (!m_manager) {
		return;
	}
	m_manager->startServer();
	m_manager->addInput(streamId, protocol, publicAddress);
}

void MediamtxStreamHandler::stop(const std::string &streamId) {
	if (!m_manager) {
		return;
	}
	m_manager->removeInput(streamId, m_protocol);
}

void MediamtxStreamHandler::prepareForShutdown() {
	s_shutdownPrepared = true;
	MediamtxManager *manager = s_manager;
	s_manager = nullptr;
	if (!manager) {
		return;
	}

	if (manager->thread() == QThread::currentThread()) {
		delete manager;
		return;
	}

	QMetaObject::invokeMethod(manager, [manager]() { delete manager; }, Qt::BlockingQueuedConnection);
}

MediamtxManager *MediamtxStreamHandler::sharedManager() {
	if (s_shutdownPrepared) {
		return nullptr;
	}
	if (!s_manager) {
		s_manager = new MediamtxManager();
		QObject::connect(s_manager, &MediamtxManager::serverStarted, s_manager,
				 []() { obs_log(LOG_INFO, "mediamtx server is ready"); });
		QObject::connect(s_manager, &MediamtxManager::serverStopped, s_manager,
				 []() { obs_log(LOG_INFO, "mediamtx server stopped"); });
	}
	return s_manager;
}
