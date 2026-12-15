#include <MediaMtxConfig.h>
#include <QSaveFile>

bool MediaMtxConfig::write(const QString &path, const RelayConfig &config, QString &error) {
	const QString contents =
		QStringLiteral("api: yes\napiAddress: 127.0.0.1:%1\n"
			       "readTimeout: 20s\nwriteTimeout: 20s\n"
			       "hls: no\n"
			       "srt: yes\nsrtAddress: 0.0.0.0:%2\n"
			       "rtsp: yes\nrtspAddress: :%3\nrtpAddress: :%4\nrtcpAddress: :%5\n"
			       "rtmp: yes\nrtmpAddress: :%6\n"
			       "webrtc: yes\nwebrtcAddress: :%7\nwebrtcLocalUDPAddress: :%8\n"
			       "moq: yes\nmoqServerKey: key.pem\nmoqServerCert: cert.pem\n"
			       "moqHTTP2Address: :%9\nmoqHTTP3Address: :%9\nmoqQUICAddress: :%10\n")
			.arg(config.mediaApiPort)
			.arg(config.srtPort)
			.arg(config.rtspPort)
			.arg(config.rtpPort)
			.arg(config.rtcpPort)
			.arg(config.rtmpPort)
			.arg(config.webRtcPort)
			.arg(config.webRtcUdpPort)
			.arg(config.moqPort)
			.arg(config.moqQuicPort);

	QSaveFile file(path);

	if (!file.open(QIODevice::WriteOnly)) {
		error = file.errorString();
		return false;
	}

	const QByteArray data = contents.toUtf8();

	if (file.write(data) != data.size() || !file.commit()) {
		error = file.errorString();
		return false;
	}

	error.clear();

	return true;
}
