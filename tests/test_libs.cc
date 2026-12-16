// Uses every library once, across the boundaries where versions have to match. No network or GPU.
#include <arrow/api.h>
#include <arrow/csv/api.h>
#include <arrow/filesystem/s3fs.h>
#include <arrow/io/memory.h>
#include <arrow/json/api.h>
#include <arrow/util/compression.h>
#include <fftw3.h>
#include <grpcpp/generic/async_generic_service.h>
#include <grpcpp/grpcpp.h>
#include <gtest/gtest.h>
#include <jemalloc/jemalloc.h>
#include <opentelemetry/exporters/otlp/otlp_grpc_exporter_factory.h>
#include <opentelemetry/exporters/otlp/otlp_grpc_exporter_options.h>
#include <opentelemetry/exporters/otlp/otlp_grpc_log_record_exporter_factory.h>
#include <opentelemetry/exporters/otlp/otlp_grpc_metric_exporter_factory.h>
#include <opentelemetry/exporters/otlp/otlp_http_exporter_factory.h>
#include <opentelemetry/sdk/trace/simple_processor_factory.h>
#include <opentelemetry/sdk/trace/tracer_provider_factory.h>
#include <opentelemetry/trace/provider.h>
#include <opentelemetry/version.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>
#include <yaml-cpp/yaml.h>

#ifdef HAVE_AWSSDK
#include <aws/core/Aws.h>
#include <aws/core/VersionConfig.h>
#endif

#include <cstdlib>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "echo.grpc.pb.h"

namespace {

// What the README's table should say.
TEST(Versions, Print) {
  std::cout << "Arrow " << arrow::GetBuildInfo().version_string << "\ngRPC " << grpc::Version()
            << "\nProtobuf " << GOOGLE_PROTOBUF_VERSION << "\nOpenTelemetry "
            << OPENTELEMETRY_VERSION << "\nspdlog " << SPDLOG_VER_MAJOR << '.' << SPDLOG_VER_MINOR
            << '.' << SPDLOG_VER_PATCH << "\nfmt " << FMT_VERSION << "\njemalloc "
            << JEMALLOC_VERSION << "\nFFTW " << fftwf_version;
#ifdef HAVE_AWSSDK
  std::cout << "\nAWS SDK " << AWS_SDK_VERSION_STRING;
#endif
  std::cout << std::endl;
}

std::shared_ptr<arrow::io::InputStream> Stream(const std::string& text) {
  return std::make_shared<arrow::io::BufferReader>(arrow::Buffer::FromString(text));
}

TEST(Arrow, ReadsCsv) {
  auto reader = arrow::csv::TableReader::Make(
      arrow::io::default_io_context(), Stream("a,b\n1,x\n2,y\n"), arrow::csv::ReadOptions::Defaults(),
      arrow::csv::ParseOptions::Defaults(), arrow::csv::ConvertOptions::Defaults());
  ASSERT_TRUE(reader.ok()) << reader.status();
  auto table = (*reader)->Read();
  ASSERT_TRUE(table.ok()) << table.status();
  EXPECT_EQ((*table)->num_rows(), 2);
}

TEST(Arrow, ReadsJson) {
  auto reader = arrow::json::TableReader::Make(arrow::default_memory_pool(), Stream("{\"a\": 1}\n{\"a\": 2}\n"),
                                               arrow::json::ReadOptions::Defaults(),
                                               arrow::json::ParseOptions::Defaults());
  ASSERT_TRUE(reader.ok()) << reader.status();
  auto table = (*reader)->Read();
  ASSERT_TRUE(table.ok()) << table.status();
  EXPECT_EQ((*table)->num_rows(), 2);
}

TEST(Arrow, Compresses) {
  const std::string in(10000, 'x');
  for (auto type : {arrow::Compression::GZIP, arrow::Compression::ZSTD, arrow::Compression::SNAPPY,
                    arrow::Compression::LZ4_FRAME, arrow::Compression::BROTLI}) {
    auto made = arrow::util::Codec::Create(type);
    ASSERT_TRUE(made.ok()) << made.status();
    auto& codec = **made;
    const auto* raw = reinterpret_cast<const uint8_t*>(in.data());
    std::vector<uint8_t> packed(codec.MaxCompressedLen(in.size(), raw));
    auto size = codec.Compress(in.size(), raw, packed.size(), packed.data());
    ASSERT_TRUE(size.ok()) << codec.name() << size.status();
    std::string out(in.size(), ' ');
    auto back = codec.Decompress(*size, packed.data(), out.size(), reinterpret_cast<uint8_t*>(out.data()));
    ASSERT_TRUE(back.ok()) << codec.name() << back.status();
    EXPECT_EQ(in, out) << codec.name();
  }
}

TEST(Arrow, OpensAnS3FileSystem) {
  ASSERT_TRUE(arrow::fs::EnsureS3Initialized().ok());
  auto options = arrow::fs::S3Options::FromAccessKey("key", "secret");
  options.region = "us-east-1";
  auto fs = arrow::fs::S3FileSystem::Make(options);
  EXPECT_TRUE(fs.ok()) << fs.status();
  fs = arrow::Status::Cancelled("closed");
  EXPECT_TRUE(arrow::fs::EnsureS3Finalized().ok());
}

class Echo final : public jetpack::EchoService::Service {
  grpc::Status Say(grpc::ServerContext*, const jetpack::Echo* in, jetpack::Echo* out) override {
    *out = *in;
    out->add_numbers(3);
    return grpc::Status::OK;
  }
};

TEST(Grpc, CallsAServer) {
  Echo service;
  int port = 0;
  grpc::ServerBuilder builder;
  builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port);
  builder.RegisterService(&service);
  auto server = builder.BuildAndStart();
  ASSERT_TRUE(server);
  auto stub = jetpack::EchoService::NewStub(
      grpc::CreateChannel("127.0.0.1:" + std::to_string(port), grpc::InsecureChannelCredentials()));
  jetpack::Echo in;
  in.set_text("hello");
  in.add_numbers(2);
  jetpack::Echo out;
  grpc::ClientContext context;
  const grpc::Status status = stub->Say(&context, in, &out);
  ASSERT_TRUE(status.ok()) << status.error_message();
  EXPECT_EQ(out.text(), "hello");
  EXPECT_EQ(out.numbers_size(), 2);
  server->Shutdown();
}

// Accepts any call, so that the exporter's request can be checked without OpenTelemetry's protos.
TEST(OpenTelemetry, ExportsASpanOverGrpc) {
  namespace otlp = opentelemetry::exporter::otlp;
  namespace sdk = opentelemetry::sdk::trace;
  int port = 0;
  grpc::AsyncGenericService service;
  grpc::ServerBuilder builder;
  builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port);
  builder.RegisterAsyncGenericService(&service);
  auto queue = builder.AddCompletionQueue();
  auto server = builder.BuildAndStart();
  ASSERT_TRUE(server);
  grpc::GenericServerContext context;
  grpc::GenericServerAsyncReaderWriter stream(&context);
  service.RequestCall(&context, &stream, queue.get(), queue.get(), nullptr);

  otlp::OtlpGrpcExporterOptions options;
  options.endpoint = "127.0.0.1:" + std::to_string(port);
  options.use_ssl_credentials = false;
  options.timeout = std::chrono::seconds(1);
  auto provider = sdk::TracerProviderFactory::Create(
      sdk::SimpleSpanProcessorFactory::Create(otlp::OtlpGrpcExporterFactory::Create(options)));
  provider->GetTracer("test")->StartSpan("span")->End();

  void* tag = nullptr;
  bool ok = false;
  ASSERT_EQ(queue->AsyncNext(&tag, &ok, std::chrono::system_clock::now() + std::chrono::seconds(5)),
            grpc::CompletionQueue::GOT_EVENT);
  EXPECT_TRUE(ok);
  EXPECT_EQ(context.method(), "/opentelemetry.proto.collector.trace.v1.TraceService/Export");
  context.TryCancel();
  provider.reset();
  server->Shutdown(std::chrono::system_clock::now());
  queue->Shutdown();
  while (queue->Next(&tag, &ok)) {
  }
}

TEST(OpenTelemetry, CreatesTheOtherExporters) {
  namespace otlp = opentelemetry::exporter::otlp;
  EXPECT_TRUE(otlp::OtlpGrpcMetricExporterFactory::Create());
  EXPECT_TRUE(otlp::OtlpGrpcLogRecordExporterFactory::Create());
  EXPECT_TRUE(otlp::OtlpHttpExporterFactory::Create());
}

TEST(Spdlog, FormatsWithFmt) {
  std::ostringstream out;
  spdlog::logger log("test", std::make_shared<spdlog::sinks::ostream_sink_mt>(out));
  log.set_pattern("%v");
  log.info("{:.1f} {}", 1.25, "MHz");
  log.flush();
  EXPECT_EQ(out.str(), "1.2 MHz\n");
}

TEST(Fftw, AConstantHasAllItsEnergyInBin0) {
  fftwf_complex data[8];
  fftwf_plan plan = fftwf_plan_dft_1d(8, data, data, FFTW_FORWARD, FFTW_ESTIMATE);
  for (auto& v : data) v[0] = 1, v[1] = 0;
  fftwf_execute(plan);
  EXPECT_FLOAT_EQ(data[0][0], 8);
  EXPECT_FLOAT_EQ(data[1][0], 0);
  fftwf_destroy_plan(plan);
}

TEST(YamlCpp, Parses) { EXPECT_EQ(YAML::Load("a: [1, 2]")["a"][1].as<int>(), 2); }

size_t Allocated() {
  size_t epoch = 1;
  size_t size = sizeof(epoch);
  EXPECT_EQ(mallctl("epoch", &epoch, &size, &epoch, size), 0);
  size_t allocated = 0;
  size = sizeof(allocated);
  EXPECT_EQ(mallctl("stats.allocated", &allocated, &size, nullptr, 0), 0);
  return allocated;
}

TEST(Jemalloc, IsBehindMalloc) {
  const size_t before = Allocated();
  void* volatile p = std::malloc(10 << 20);
  EXPECT_GE(Allocated(), before + (9 << 20));  // caches may shrink meanwhile
  std::free(p);
}

#ifdef HAVE_AWSSDK
TEST(AwsSdk, Starts) {
  Aws::SDKOptions options;
  Aws::InitAPI(options);
  Aws::ShutdownAPI(options);
}
#endif

}  // namespace
