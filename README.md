# docker-jetpack

Docker base images for arm64 and the Jetson with a curated set of C++ libraries:

| Image | Base | For |
|---|---|---|
| `jp6-l4tcuda-{dev,runtime}` | `l4t-cuda:12.2.12` (JetPack 6, Ubuntu 22.04, CUDA 12.2) | Jetson, GPU |
| `jp6-full-dev` | `l4t-jetpack:r36.4.0` (JetPack 6.1 and later, CUDA 12.6, cuDNN, TensorRT, VPI) | Neural networks. Very large |
| `jetpack-arm64-cpu-{dev,runtime}` | `ubuntu:26.04` | arm64 without a GPU |

`dev` has build tools and headers, `runtime` only shared libraries.

The cuda image and its Dockerfile are named after the JetPack release, which fixes the Ubuntu and CUDA versions, and the l4t-cuda base. That is not the full JetPack: it has no cuDNN, TensorRT or VPI. `jp6-full` has those, with the same libraries copied in. Another release gets its own `Dockerfile.jp<n>.l4tcuda` and `jp<n>-l4tcuda-*` images. The cpu image does not depend on JetPack.

## Libraries

The cpu image takes everything from packages: Ubuntu's, and Apache's for Arrow 26.0.1 with S3. It has gRPC 1.51, Protobuf 3.21, OpenTelemetry 1.23 and spdlog 1.15, and no AWS SDK of its own. Messages are compatible between the two images; generated code and binaries are not.

The cuda image builds its own, because Ubuntu 22.04's are missing or too old:

| Library | Version | Notes |
|---|---|---|
| [jemalloc](https://github.com/jemalloc/jemalloc) | 5.4.0 | Preloaded in `runtime`, only installed in `dev` |
| [fmt](https://github.com/fmtlib/fmt) | 12.2.1 | |
| [spdlog](https://github.com/gabime/spdlog) | 1.17.0 | Uses fmt |
| [Abseil](https://github.com/abseil/abseil-cpp) | 20250512.1 | |
| [Protobuf](https://github.com/protocolbuffers/protobuf) | 35.1 | |
| [gRPC](https://github.com/grpc/grpc) | 1.83.2 | |
| [AWS SDK C++](https://github.com/aws/aws-sdk-cpp) | 1.11.778 | S3, STS, IAM, Cognito, Transfer, Config. For Arrow's S3 support |
| [xsimd](https://github.com/xtensor-stack/xsimd) | 14.2.0 | Header-only. For Arrow |
| [Apache Arrow](https://github.com/apache/arrow) | 26.0.1 | With S3, CUDA, CSV and JSON. No Compute or Dataset |
| [OpenTelemetry C++](https://github.com/open-telemetry/opentelemetry-cpp) | 1.30.0 | OTLP over gRPC and HTTP |
| FFTW, yaml-cpp | 3.3.8, 0.7 | Ubuntu's. `runtime` has only single-precision FFTW |
| [GoogleTest](https://github.com/google/googletest) | 1.18.0 | `dev` only |

### Choosing versions

- **Abseil, Protobuf and gRPC move together.** Take a gRPC release a few months old, and the Protobuf and Abseil versions in its `third_party/`. The current set is also the one OpenTelemetry 1.30 is released with.
- **AWS SDK and xsimd** are the versions in Arrow's `cpp/thirdparty/versions.txt`.
- **GCC 12** builds everything in the cuda image: Arrow 26 asks for it, and it is the newest that CUDA 12.2 accepts. Abseil, Protobuf, gRPC and OpenTelemetry are built as C++20, like Arrow.
- **Ubuntu updates** come in when `APT_DATE` in the Dockerfiles changes. In the cuda image that rebuilds everything.

## Pull

```bash
docker pull ghcr.io/hurdad/jp6-l4tcuda-dev:latest
docker pull ghcr.io/hurdad/jp6-l4tcuda-runtime:latest
docker pull ghcr.io/hurdad/jp6-full-dev:latest
docker pull ghcr.io/hurdad/jetpack-arm64-cpu-dev:latest
docker pull ghcr.io/hurdad/jetpack-arm64-cpu-runtime:latest
```

## Build locally

On an arm64 machine. For the cuda image, `--build-arg JOBS=` sets the parallel compile jobs (default 6) and `ARROW_JOBS` those for Arrow, which needs more memory (default 4). The defaults are for 6 cores and 8 GB.

```bash
docker build -f Dockerfile.jp6.l4tcuda --target dev     -t jp6-l4tcuda:dev .
docker build -f Dockerfile.jp6.l4tcuda --target runtime -t jp6-l4tcuda:runtime .
docker build -f Dockerfile.jp6.full --target dev     -t jp6-full:dev --build-arg LIBS_IMAGE=jp6-l4tcuda:dev .
docker build -f Dockerfile --target dev             -t jetpack-arm64-cpu:dev .
```

The cuda image compiles everything from source, which takes hours on an Orin Nano; the cpu image takes minutes and also builds on x86.

## Usage

```bash
# Needs the NVIDIA Container Runtime
docker run --rm -it --runtime=nvidia ghcr.io/hurdad/jp6-l4tcuda-dev:latest
```

## Testing

`tests/` is a small program that uses every library once: a gRPC call to its own server with generated code, an OpenTelemetry export, Arrow's readers and codecs, and so on. It prints the versions it was built with.

```bash
docker build -f Dockerfile.jp6.l4tcuda --target test .           # on the dev image
docker build -f Dockerfile.jp6.l4tcuda --target test-runtime .   # and on the runtime image
docker build -f Dockerfile.jp6.l4tcuda --target test-libs .      # jemalloc's, Abseil's, Arrow's and OpenTelemetry's own tests; hours
```

`docker build` has no GPU, so run the CUDA tests (a kernel, and Arrow's CUDA support) afterwards:

```bash
docker build -f Dockerfile.jp6.l4tcuda --target test -t jp6-l4tcuda:test .
docker run --rm --runtime=nvidia jp6-l4tcuda:test /tests/build/test_cuda
```

`jp6-full` has a `test` target too, with `/tests/build/test_tensorrt` for cuDNN and TensorRT. Programs that link TensorRT during `docker build` need `-Wl,--allow-shlib-undefined`: some driver libraries are only there with `--runtime=nvidia`.

The cpu image has `test` and `test-runtime` as well.

## CI

GitHub Actions tests the images and pushes them to GHCR:

| Image | Runs on | When |
|---|---|---|
| cpu | GitHub's arm64 runner | Every push to `main`, and version tags. Pull requests are tested, not pushed |
| cuda, full | Self-hosted Jetson, label `jetson6` | Version tags, or started by hand from the Actions page. Takes hours |
