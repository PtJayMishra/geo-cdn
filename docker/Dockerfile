# syntax=docker/dockerfile:1
# Build from the project folder: docker build -f docker/Dockerfile .

FROM debian:trixie-slim AS toolchain
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      g++ cmake ninja-build libboost-dev nlohmann-json3-dev libspdlog-dev libssl-dev \
      zlib1g-dev libbrotli-dev libgtest-dev pkg-config libpqxx-dev libhiredis-dev \
 && rm -rf /var/lib/apt/lists/*

FROM toolchain AS build
# Compilers to run at once. Each needs up to 1 GB of memory.
ARG JOBS=4
WORKDIR /source
COPY backend/CMakeLists.txt ./
COPY backend/include include
COPY backend/src src
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCDN_BUILD_TESTS=OFF \
 && cmake --build /build -j "$JOBS" --target cdn_node \
 && strip /build/cdn_node

FROM build AS build-api
ARG JOBS=4
RUN cmake --build /build -j "$JOBS" --target cdn_api \
 && strip /build/cdn_api

FROM debian:trixie-slim AS api
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      libspdlog1.15 libssl3t64 zlib1g libbrotli1 libpqxx-7.10 libhiredis1.1.0 curl \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --system --uid 10001 --no-create-home --shell /usr/sbin/nologin cdn
COPY --from=build-api /build/cdn_api /usr/local/bin/cdn_api
COPY database/migrations /usr/share/cdn/migrations
ENV MIGRATIONS_DIR=/usr/share/cdn/migrations
USER cdn
ENTRYPOINT ["cdn_api"]

FROM debian:trixie-slim AS runtime
# curl is for the health check, openssl for making a test certificate.
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      libspdlog1.15 libssl3t64 zlib1g libbrotli1 curl openssl \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --system --uid 10001 --no-create-home --shell /usr/sbin/nologin cdn \
 && install -d -o cdn -g cdn /var/cache/cdn /var/lib/cdn /certs
COPY --from=build /build/cdn_node /usr/local/bin/cdn_node
COPY docker/make-cert.sh /usr/local/bin/make-cert
COPY docker/config /etc/cdn
USER cdn
WORKDIR /var/cache/cdn
ENTRYPOINT ["cdn_node"]
CMD ["--help"]
