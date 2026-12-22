# syntax=docker/dockerfile:1
# Optional container build for Safe Sentinel (x64). Uses the pinned CMake
# FetchContent dependencies; see docs/install-guide.md for volume/config notes.
FROM ubuntu:24.04 AS builder
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates cmake ninja-build g++ git curl pkg-config \
      libsodium-dev libcurl4-openssl-dev ffmpeg \
      libavformat-dev libavcodec-dev libavutil-dev libswscale-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake --preset linux-release -DSENTINEL_BUILD_TESTS=OFF -DSENTINEL_BUILD_DESKTOP=OFF \
    && cmake --build --preset linux-release --target safe-sentinel sentinel-media-child

FROM ubuntu:24.04 AS runtime
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates curl ffmpeg libsodium23 libgomp1 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --uid 10001 --home-dir /data --shell /usr/sbin/nologin safe-sentinel \
    && mkdir -p /opt/safe-sentinel/bin /opt/safe-sentinel/lib /opt/safe-sentinel/web \
                /opt/safe-sentinel/licenses /opt/safe-sentinel/models /opt/safe-sentinel/configs \
                /etc/safe-sentinel /data \
    && chown -R safe-sentinel:safe-sentinel /data /etc/safe-sentinel

COPY --from=builder /src/build/linux-release/bin/safe-sentinel /opt/safe-sentinel/bin/
COPY --from=builder /src/build/linux-release/bin/sentinel-media-child /opt/safe-sentinel/bin/
COPY --from=builder /src/build/linux-release/_deps/onnxruntime_prebuilt-src/lib/libonnxruntime.so* /opt/safe-sentinel/lib/
COPY web/ /opt/safe-sentinel/web/
COPY licenses/ /opt/safe-sentinel/licenses/
COPY models/manifest.json /opt/safe-sentinel/models/
COPY configs/sentinel.example.json /opt/safe-sentinel/configs/
COPY README.md THIRD_PARTY_NOTICES.md /opt/safe-sentinel/
COPY packaging/docker/entrypoint.sh /usr/local/bin/entrypoint.sh
RUN chmod 0755 /usr/local/bin/entrypoint.sh /opt/safe-sentinel/bin/*

ENV LD_LIBRARY_PATH=/opt/safe-sentinel/lib
ENV SAFE_SENTINEL_CONFIG=/etc/safe-sentinel/sentinel.json
ENV SAFE_SENTINEL_DATA_DIR=/data
EXPOSE 8080
VOLUME ["/data", "/etc/safe-sentinel"]
USER safe-sentinel
HEALTHCHECK --interval=30s --timeout=5s --start-period=20s --retries=3 \
  CMD curl -fsS http://127.0.0.1:8080/api/health >/dev/null || exit 1
ENTRYPOINT ["/usr/local/bin/entrypoint.sh"]
