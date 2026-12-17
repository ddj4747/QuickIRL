# Relay

The relay starts an HTTPS API server on port 8080 by default. It creates
`key.pem` and `cert.pem` in `RELAY_CONFIG_DIR`, or beside the executable if
that variable is unset.

On first startup the relay generates `api-key` and `obs-key` in the same
directory and prints their paths. Run `obs-relay --generate-api-key` with the
same `RELAY_CONFIG_DIR` to replace the API key and print the new one. Running
servers use the replacement for subsequent requests. Send the API key in the
`Authorization` header for each request.

The API maintains an in-memory feed list and starts backends asynchronously.
The list is lost when the relay exits.
Protocols are case-insensitive: `MoQ`, `SRT`, `WebRTC`, `RTSP`, `RTMP`,
and `SRTLA`. Stream keys accept 1–128 ASCII letters, digits, hyphens,
underscores, periods and tildes. The names `.` and `..` are invalid. A rejected
request returns `400` with a JSON `error` that explains why. Multiple SRTLA
feeds can share the configured ports. Each key also reserves its `-client`
and `-stats` IDs on the same SRTLA listener. Conflicts return `409`.

- `POST /feeds` with JSON `{"protocol":"SRT","streamKey":"example"}` adds a
  feed and returns `202` with a `link` to the requested feed. Duplicate stream
  keys return `409`. The link is returned immediately; check the feed status to
  see when startup completes. The response also includes `readPort` and
  `readStreamId`, which an SRT caller uses to read the feed from the relay
  host. SRTLA feeds are read from `ports.srtla_srt` with stream ID
  `<streamKey>-client`; other feeds are read from `ports.srt`.
- `DELETE /feeds` with the same JSON starts removal and returns `202`, or `404`
  if it does not exist.
- `GET /feeds` returns a JSON array of objects containing `protocol`,
  `streamKey`, `link`, `status` (`starting`, `running`, `stopping`, or
  `failed`), and `available`. A running feed can be idle. SRTLA becomes available
  when go-irl accepts a publisher. Other feeds follow MediaMTX path availability.
  The decoder may still need to wait for a keyframe. Failed entries include an
  `error` field.
- `GET /feeds?streamKey=example&knownAvailable=0&waitMs=25000` waits up to
  25 seconds for availability to change, the feed to fail, or the feed to
  disappear. Set `knownAvailable=1` when waiting for a disconnect. The response
  contains the full feed list. If 16 requests are already waiting, the relay
  returns the current list immediately.
- `GET /obs-control` returns the public OBS control HTTPS `address` and OBS
  `websocket` connection URL, for example
  `{"address":"https://relay.example:8081","websocket":"wss://relay.example:8081/_relay/obs"}`.
  Both URLs use the configured OBS control port.
- `GET /status` returns `{"status":"ok"}` while the authenticated API is
  responding; it does not check the health of each feed.

The relay looks up its public IPv4 address asynchronously through Qt Network
at startup and every five minutes. Set `RELAY_IP_DISCOVERY_URL` to override
the default `https://api.ipify.org` endpoint or set it to an empty string to
disable discovery. Until discovery succeeds, links use the request's `Host`
header. Existing feed links update when an address is discovered. If a later lookup fails, the last discovered
address is retained.

Optionally set `RELAY_PUBLIC_HOST` to an IP address or domain (without a scheme
or port) to override discovery. Links use the configured protocol ports, so Docker
mappings and any external firewall must allow those ports. If Docker maps a
different external port, clients must adjust the link. SRTLA uses the returned
server URL and the stream key separately. The detected outbound address may not
be reachable from the internet on every network, especially behind NAT or a VPN.

Invalid request bodies return `400`, and an incorrect API key returns `401`.

To try the API interactively, run `python tools/relay_api_tester.py` from the
repository root. Enter the relay host, port, and API key, then use the feed
buttons to send requests. Like the plugin API tester, this tool accepts the
relay's self-signed TLS certificate without verifying its identity.

Build the Docker image from the repository root so the shared certificate code
is included:

```sh
docker build -f relay/Dockerfile -t obs-relay .
```

On first startup, the relay creates `relay.yml` in `RELAY_CONFIG_DIR`, or
beside the executable when that variable is unset. Edit this file and restart
the relay to change its listening ports. Omitted ports use the defaults below;
invalid or unknown settings prevent startup. The MediaMTX API listens only on
localhost. The relay manages `mediamtx.yml` separately; do not edit that file.

```yaml
ports:
  api: 8080
  obs_control: 8081
  srtla: 5000
  srtla_srt: 5001
  srt: 8890
  rtsp: 8554
  rtp: 8000
  rtcp: 8001
  rtmp: 1935
  webrtc: 8889
  webrtc_udp: 8189
  moq: 8892
  moq_quic: 8893
  media_api: 9997
```

All ports must be integers between 1 and 65535. MediaMTX requires an even
`rtp` port followed immediately by `rtcp`. Reserve `srtla_srt` for both
UDP media and the local TCP broker. Only UDP needs publishing for that port.
WebRTC uses the `webrtc` TCP port for signaling and `webrtc_udp` for ICE.
The relay uses the configured ports in publish links. Make sure the chosen ports are available and that
Docker port mappings and firewall rules match. In Docker, mount a persistent
directory at `/var/lib/relay` to edit and retain `relay.yml`, certificates,
and the API key. For example, after creating that directory and its config:

```sh
docker run -v /path/to/relay-data:/var/lib/relay -p 8082:8082 obs-relay
```

Set `ports.api: 8082` in the mounted file for this example. The image's
`EXPOSE` metadata lists the default ports and does not publish them.

## OBS control relay

The relay exposes a separate HTTPS control port, `ports.obs_control` (default
`8081`). HTTP clients use the relay's `api-key` in the `Authorization`
header. The relay accepts one OBS control connection at a time; OBS connects
to `wss://relay-host:8081/_relay/obs` with the separate `obs-key` as its
`Authorization` header. Both keys are generated in `RELAY_CONFIG_DIR` on
first startup. Run `obs-relay --generate-obs-key` to replace and print the OBS
key. Key changes apply to new connections; disconnect an existing OBS session
to revoke it. Protect both keys, and verify or pin the relay's certificate when
connecting to its self-signed TLS server.

The OBS plugin does not yet implement this connection. Once it does, callers
can send the same method and path used by the plugin's HTTP API to this port:
`GET /getBitrates`, `GET /getSceneList`, `GET /streamState`,
`GET /getPluginSources`, `POST /setActiveScene`, `POST /startStream`, and
`POST /stopStream`. The query string, request body, and Content-Type are
forwarded. Other paths are not forwarded. There is no inbound listener on the
OBS machine in this design. Docker users must publish the control port, e.g.
`-p 8081:8081`.

The WebSocket carries UTF-8 JSON text messages. Each request has a unique ID:

```json
{"type":"request","id":"...","method":"POST","target":"/setActiveScene?sceneName=Scene","content_type":"","body_base64":""}
```

The OBS client must execute the requested operation using its shared OBS command
handlers and send one response with the same ID:

```json
{"type":"response","id":"...","status":200,"content_type":"application/json","body_base64":"e30="}
```

`target` includes the query string. Bodies are base64 encoded bytes; an empty
body is `""`. Status must be an integer from 200 to 599. The relay forwards
the status, body and Content-Type, with no other headers or credentials. HTTP
request and response bodies are limited to 64 KiB. Multiple requests can be in
flight and responses may arrive out of order. The relay returns `503` when OBS
is disconnected or capacity is exhausted, and `504` after 15 seconds without
a response. A timeout does not prove that OBS did not execute the command, so
clients should not automatically retry operations that change state.

`FeedContext` wraps one feed's protocol, stream key, address, and asynchronous
start/stop lifecycle. It uses a shared MediaMTX manager for supported media
protocols, or a go-irl process for SRTLA, and reports state through Qt signals.
Create contexts and their managers on the same Qt thread, keep a context alive
until it has stopped, and use unique stream keys per MediaMTX manager. Each
SRTLA context owns a go-irl process using the configured shared SRTLA port.
The API owns and manages its contexts.

Request handlers run on HTTP worker threads. For handlers that start or
stop Qt-owned process managers, `API_Endpoint::postToEventLoop` queues a
callback on the application thread and returns immediately. Capture request
values by value, not references to the HTTP request or response: the callback
may run after the handler returns. Start processes asynchronously there and use
their signals to record completion or failure; do not block the Qt event loop.
A successful queue operation only means the callback was accepted, not that
the feed is ready. A handler that returns before completion should use an
appropriate response such as `202 Accepted` and expose the eventual status.
