# docker-jetpack

[![Build Docker Images](https://github.com/hurdad/docker-jetpack/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/hurdad/docker-jetpack/actions/workflows/build.yml)
[![CVE Scan](https://github.com/hurdad/docker-jetpack/actions/workflows/cve.yml/badge.svg?branch=main)](https://github.com/hurdad/docker-jetpack/actions/workflows/cve.yml)

Docker base images for the Jetson with a curated set of C++ libraries:

| Image | Base | For |
|---|---|---|
| `jetpack6-l4t-cuda-{dev,runtime}` | `l4t-cuda:12.2.12` (JetPack 6, Ubuntu 22.04, CUDA 12.2) | Everything else on the GPU |
| `jetpack6-l4t-jetpack-{dev,runtime}` | `l4t-jetpack:r36.4.0` (JetPack 6.1 and later, CUDA 12.6, cuDNN, TensorRT, VPI) | Neural networks. `runtime` is `l4t-cuda:12.6.11` plus cuDNN and TensorRT, without VPI and OpenCV |

`dev` has build tools and headers, `runtime` only shared libraries.

The Jetson images and their Dockerfiles are named after the JetPack release and NVIDIA's base image: `Dockerfile.jp6.l4t-cuda` is JetPack 6 on `l4t-cuda`. That base has no cuDNN, TensorRT or VPI; `l4t-jetpack` does, and gets the same libraries copied in.

## Libraries

They are built from source, because Ubuntu 22.04's are missing or too old:

| Library | Version | Notes |
|---|---|---|
| [jemalloc](https://github.com/jemalloc/jemalloc) | 5.4.0 | Not preloaded: link it, or set `LD_PRELOAD=/usr/local/lib/libjemalloc.so` |
| [fmt](https://github.com/fmtlib/fmt) | 12.2.1 | |
| [spdlog](https://github.com/gabime/spdlog) | 1.17.0 | Uses fmt |
| [Abseil](https://github.com/abseil/abseil-cpp) | 20250512.1 | |
| [Protobuf](https://github.com/protocolbuffers/protobuf) | 35.1 | |
| [gRPC](https://github.com/grpc/grpc) | 1.83.2 | With c-ares 1.34.9 |
| [AWS SDK C++](https://github.com/aws/aws-sdk-cpp) | 1.11.951 | S3, STS, IAM, Cognito, Transfer, Config. For Arrow's S3 support |
| [xsimd](https://github.com/xtensor-stack/xsimd) | 14.3.0 | Header-only. For Arrow |
| [Apache Arrow](https://github.com/apache/arrow) | 27.0.0 | With S3, CUDA, CSV and JSON, and uriparser 1.0.3. No Compute or Dataset |
| [OpenTelemetry C++](https://github.com/open-telemetry/opentelemetry-cpp) | 1.30.0 | OTLP over gRPC and HTTP |
| [libpqxx](https://github.com/jtv/libpqxx) | 7.10.0 | PostgreSQL client, on Ubuntu's libpq |
| [GoogleTest](https://github.com/google/googletest) | 1.18.0 | `dev` only |

What Ubuntu 22.04 has in a good enough version is left to the images built on these, such as `libfftw3-dev`. The exception is yaml-cpp 0.7, which is in all of them.

### Choosing versions

- **Abseil, Protobuf and gRPC move together.** Take a gRPC release a few months old, and the Protobuf and Abseil versions in its `third_party/`. The current set is also the one OpenTelemetry 1.30 is released with.
- **xsimd** is the version in Arrow's `cpp/thirdparty/versions.txt`. The **AWS SDK**, gRPC's **c-ares** and Arrow's **uriparser** are newer than what Arrow and gRPC come with, for CVE fixes.
- **GCC 12** builds everything in the cuda image: Arrow asks for it, and it is the newest that CUDA 12.2 accepts. Abseil, Protobuf, gRPC and OpenTelemetry are built as C++20, like Arrow.
- **Ubuntu updates** come in when `APT_DATE` in the Dockerfiles changes. In the cuda image that rebuilds everything.

## Pull

```bash
docker pull ghcr.io/hurdad/jetpack6-l4t-cuda-dev:latest
docker pull ghcr.io/hurdad/jetpack6-l4t-cuda-runtime:latest
docker pull ghcr.io/hurdad/jetpack6-l4t-jetpack-dev:latest
docker pull ghcr.io/hurdad/jetpack6-l4t-jetpack-runtime:latest
```

| Tag | |
|---|---|
| `latest`, `main` | The newest build |
| `2027-01-01` | The newest build with Ubuntu's updates as of that date (`APT_DATE` in the Dockerfiles). Moves when a library is updated |
| `2027-01-01-<commit>` | That date and the first 7 characters of the commit it was built from. Only moves if the same commit is built again |

To stay on exactly one build, use its digest: `jetpack6-l4t-cuda-dev@sha256:...`.

## Build locally

On an arm64 machine. For `jetpack6-l4t-cuda`, `--build-arg JOBS=` sets the parallel compile jobs (default 6) and `ARROW_JOBS` those for Arrow, which needs more memory (default 4). The defaults are for 6 cores and 8 GB.

```bash
docker build -f Dockerfile.jp6.l4t-cuda --target dev     -t jetpack6-l4t-cuda:dev .
docker build -f Dockerfile.jp6.l4t-cuda --target runtime -t jetpack6-l4t-cuda:runtime .
docker build -f Dockerfile.jp6.l4t-jetpack --target dev     -t jetpack6-l4t-jetpack:dev     --build-arg LIBS_IMAGE=jetpack6-l4t-cuda:dev .
docker build -f Dockerfile.jp6.l4t-jetpack --target runtime -t jetpack6-l4t-jetpack:runtime --build-arg LIBS_IMAGE=jetpack6-l4t-cuda:dev .
```

`jetpack6-l4t-cuda` compiles everything from source, which takes hours on an Orin Nano.

## Usage

```bash
# Needs the NVIDIA Container Runtime
docker run --rm -it --runtime=nvidia ghcr.io/hurdad/jetpack6-l4t-cuda-dev:latest
```

## Testing

`tests/` is a small program that uses every library once: gRPC calls to its own server with and without TLS, OpenTelemetry exports of spans, metrics and logs, an S3 request, Arrow's readers, IPC and codecs, and so on. Servers are local, so it needs no network. It prints the versions it was built with.

```bash
docker build -f Dockerfile.jp6.l4t-cuda --target test .           # on the dev image
docker build -f Dockerfile.jp6.l4t-cuda --target test-runtime .   # and on the runtime image
docker build -f Dockerfile.jp6.l4t-cuda --target test-libs .      # jemalloc's, Abseil's, Arrow's and OpenTelemetry's own tests; hours
```

`docker build` has no GPU, so run the CUDA tests (a kernel, cuFFT, and Arrow's CUDA support) afterwards:

```bash
docker build -f Dockerfile.jp6.l4t-cuda --target test -t jetpack6-l4t-cuda:test .
docker run --rm --runtime=nvidia jetpack6-l4t-cuda:test /tests/build/test_cuda
```

`jetpack6-l4t-jetpack` has `test` and `test-runtime` too, with `/tests/build/test_tensorrt` for cuDNN and TensorRT. Programs that link TensorRT during `docker build` need `-Wl,--allow-shlib-undefined`: some driver libraries are only there with `--runtime=nvidia`.

## CI

The "Build Docker Images" workflow tests the images and pushes them to GHCR. It runs on the self-hosted Jetson (label `jetson6`) for hours, so only for version tags or when started by hand from the Actions page. The CUDA and TensorRT tests run there too. Each pair of images is only pushed if its tests pass.

The "CVE Scan" workflow runs every Monday on GitHub's machines and after each build. It fails, and its badge turns red, when:

- a published image has a high or critical CVE in a package that Ubuntu has fixed (the next build picks the fix up, if `APT_DATE` in the Dockerfiles is moved)
- a library compiled into the published image, or one that Arrow or OpenTelemetry downloads to build with, has any known CVE in [OSV](https://osv.dev), which `cve/check_libs.py` looks up, as scanners don't see those

Kernel headers are left out: no kernel runs from an image. CVEs without a fix are counted in the report only. NVIDIA's own libraries are not covered, nor is code that a library has copied into its own source. GitHub stops the weekly run after 60 days without a commit; the Actions page has a button to start it again.

## License

The files in this repository are under the [Apache License 2.0](LICENSE). The images also contain software under other licenses, among them NVIDIA's for CUDA, cuDNN and TensorRT (`/NGC-DL-CONTAINER-LICENSE` in the l4t-cuda images) and those of Ubuntu's packages (`/usr/share/doc`).
