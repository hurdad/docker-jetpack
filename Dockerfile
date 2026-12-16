# Ubuntu 26.04, CPU only. Everything comes from packages: Ubuntu's, and Apache's for Arrow, because
# Ubuntu's own libarrow is built without S3. For CUDA on a Jetson see Dockerfile.jp6.l4t-cuda.
FROM ubuntu:26.04 AS base
ENV DEBIAN_FRONTEND=noninteractive
# Change to pick up Ubuntu's latest updates.
ARG APT_DATE=2026-12-15
RUN echo "apt as of ${APT_DATE}" \
    && apt-get update \
    && apt-get upgrade -y \
    && apt-get install -y --no-install-recommends ca-certificates wget \
    && wget -q -O /tmp/arrow.deb \
         https://packages.apache.org/artifactory/arrow/ubuntu/apache-arrow-apt-source-latest-resolute.deb \
    && apt-get install -y /tmp/arrow.deb \
    && rm -rf /tmp/arrow.deb /var/lib/apt/lists/*

FROM base AS builder
ARG ARROW_VERSION=26.0.1
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential \
        cmake \
        git \
        libarrow-dev=${ARROW_VERSION}-1 \
        libarrow-s3-dev=${ARROW_VERSION}-1 \
        libfftw3-dev \
        libgrpc++-dev \
        libgtest-dev \
        libjemalloc-dev \
        libprotobuf-dev \
        libspdlog-dev \
        libssl-dev \
        libyaml-cpp-dev \
        ninja-build \
        opentelemetry-cpp-dev \
        pkg-config \
        protobuf-compiler \
        protobuf-compiler-grpc \
    && rm -rf /var/lib/apt/lists/*

FROM builder AS test
COPY tests/ /tests/
RUN cmake -S /tests -B /tests/build -GNinja -DCMAKE_BUILD_TYPE=Release \
    && cmake --build /tests/build \
    && /tests/build/test_libs

FROM builder AS dev
WORKDIR /workspace
CMD ["/bin/bash"]

FROM base AS runtime
ARG ARROW_VERSION=26.0.1
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        libarrow2600=${ARROW_VERSION}-1 \
        libarrow-s3-2600=${ARROW_VERSION}-1 \
        libfftw3-single3 \
        libgrpc++1.51t64 \
        libjemalloc2 \
        libprotobuf32t64 \
        libspdlog1.15 \
        libssl3t64 \
        libyaml-cpp0.8 \
        opentelemetry-cpp \
    && rm -rf /var/lib/apt/lists/*
ENV LD_PRELOAD=libjemalloc.so.2
ENV MALLOC_CONF=background_thread:true,metadata_thp:auto,dirty_decay_ms:5000,muzzy_decay_ms:5000,narenas:4
WORKDIR /app
CMD ["/bin/bash"]

# The same program on the runtime image: finds libraries missing there.
FROM runtime AS test-runtime
COPY --from=test /tests/build/test_libs /tests/build/test_libs
RUN /tests/build/test_libs

# What a build without --target gives.
FROM runtime
