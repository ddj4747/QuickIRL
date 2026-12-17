#pragma once

#include <ConnectionHandler.h>
#include <PortForwardUtils.h>
#include <StreamHandler.h>
#include <vector>

class UpnpConnectionHandler final : public ConnectionHandler {
public:
	using ConnectionHandler::ConnectionHandler;
	~UpnpConnectionHandler() override;
	void start(const std::string &streamId, StreamProtocol protocol) override;
	void stop() override;
	uint16_t localSrtPort() const override;

private:
	static constexpr uint16_t c_srtlaPort = 5000;
	static constexpr uint16_t c_srtPort = 8890;
	static constexpr uint16_t c_rtmpPort = 1935;
	static constexpr uint16_t c_rtspPort = 8554;
	static constexpr uint16_t c_rtpPort = 8000;
	static constexpr uint16_t c_rtcpPort = 8001;
	static constexpr uint16_t c_webRtcPort = 8889;
	static constexpr uint16_t c_webRtcUdpPort = 8189;
	static constexpr uint16_t c_moqPort = 8892;
	static constexpr uint16_t c_moqQuicPort = 8893;

	struct ConnectionPort {
		uint16_t port;
		PortForwarder::Protocol protocol;
	};

	void startStream();
	static std::vector<ConnectionPort> forwardingPorts(StreamProtocol protocol);
	std::vector<PortForwarder *> m_forwarders;
	size_t m_pending = 0;
	std::string m_streamId;
	StreamProtocol m_protocol{};
	StreamHandler *m_streamHandler{nullptr};
};
