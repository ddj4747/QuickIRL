FROM ubuntu:24.04 AS build

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build pkg-config qt6-base-dev python3 python3-venv ca-certificates \
    && rm -rf /var/lib/apt/lists/*

RUN python3 -m venv /opt/conan \
    && /opt/conan/bin/pip install --no-cache-dir conan==2.34.0 \
    && /opt/conan/bin/conan profile detect

WORKDIR /src
COPY relay/conanfile.py relay/conandata.yml ./
RUN /opt/conan/bin/conan install . --output-folder=/deps --build=missing \
       -s build_type=Release -s compiler.cppstd=gnu20 \
       -c tools.cmake.cmaketoolchain:generator=Ninja

# BuildKit sets TARGETARCH. Without it, fall back to the build machine's arch instead of guessing.
ARG TARGETARCH
COPY relay/download_dependencies.py ./download_dependencies.py
RUN python3 download_dependencies.py "${TARGETARCH:-$(dpkg --print-architecture)}" .deps

COPY common /common
COPY relay/ .
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=/deps/generators/conan_toolchain.cmake \
    && cmake --build /build --parallel \
    && strip /build/obs-relay

FROM ubuntu:24.04

EXPOSE 8080/tcp 8081/tcp 5000/udp 5001/udp 8890/udp 8554/tcp 8554/udp 8000/udp 8001/udp \
       1935/tcp 8889/tcp 8189/udp 8892/tcp 8892/udp 8893/udp

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    libqt6core6t64 libqt6network6t64 ca-certificates tini \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --create-home relay \
    && mkdir -p /var/lib/relay && chown relay:relay /var/lib/relay

COPY --from=build /build/obs-relay /build/go-irl /build/mediamtx /usr/local/bin/
WORKDIR /var/lib/relay
USER relay
ENV RELAY_CONFIG_DIR=/var/lib/relay
VOLUME /var/lib/relay
# tini runs as PID 1 so the go-irl shared-listener brokers, which outlive the go-irl
# process that started them, are reaped instead of piling up as zombies.
ENTRYPOINT ["/usr/bin/tini", "--", "/usr/local/bin/obs-relay"]
