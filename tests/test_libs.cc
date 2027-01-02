// Uses every library once, across the boundaries where versions have to match. No network or GPU.
#include <arrow/api.h>
#include <arrow/csv/api.h>
#include <arrow/filesystem/s3fs.h>
#include <arrow/io/compressed.h>
#include <arrow/io/memory.h>
#include <arrow/ipc/api.h>
#include <arrow/json/api.h>
#include <arrow/util/compression.h>
#include <arpa/inet.h>
#include <grpcpp/ext/proto_server_reflection_plugin.h>
#include <grpcpp/generic/async_generic_service.h>
#include <grpcpp/grpcpp.h>
#include <gtest/gtest.h>
#include <jemalloc/jemalloc.h>
#include <opentelemetry/exporters/otlp/otlp_grpc_exporter_factory.h>
#include <opentelemetry/exporters/otlp/otlp_grpc_exporter_options.h>
#include <opentelemetry/exporters/otlp/otlp_grpc_log_record_exporter_factory.h>
#include <opentelemetry/exporters/otlp/otlp_grpc_log_record_exporter_options.h>
#include <opentelemetry/exporters/otlp/otlp_grpc_metric_exporter_factory.h>
#include <opentelemetry/exporters/otlp/otlp_grpc_metric_exporter_options.h>
#include <opentelemetry/exporters/otlp/otlp_http_exporter_factory.h>
#include <opentelemetry/exporters/otlp/otlp_http_exporter_options.h>
#include <opentelemetry/sdk/logs/logger_provider.h>
#include <opentelemetry/sdk/logs/logger_provider_factory.h>
#include <opentelemetry/sdk/logs/simple_log_record_processor_factory.h>
#include <opentelemetry/sdk/metrics/export/periodic_exporting_metric_reader_factory.h>
#include <opentelemetry/sdk/metrics/meter_provider.h>
#include <opentelemetry/sdk/trace/simple_processor_factory.h>
#include <opentelemetry/sdk/trace/tracer_provider.h>
#include <opentelemetry/sdk/trace/tracer_provider_factory.h>
#include <opentelemetry/trace/provider.h>
#include <opentelemetry/version.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <pqxx/pqxx>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>
#include <sys/socket.h>
#include <unistd.h>
#include <yaml-cpp/yaml.h>

#include <aws/core/Aws.h>
#include <aws/core/VersionConfig.h>

#include <chrono>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "echo.grpc.pb.h"

namespace otlp = opentelemetry::exporter::otlp;
namespace logs_sdk = opentelemetry::sdk::logs;
namespace metrics_sdk = opentelemetry::sdk::metrics;
namespace trace_sdk = opentelemetry::sdk::trace;

namespace {

// What the README's table should say.
TEST(Versions, Print) {
  std::cout << "Arrow " << arrow::GetBuildInfo().version_string << "\ngRPC " << grpc::Version()
            << "\nProtobuf " << GOOGLE_PROTOBUF_VERSION << "\nOpenTelemetry "
            << OPENTELEMETRY_VERSION << "\nspdlog " << SPDLOG_VER_MAJOR << '.' << SPDLOG_VER_MINOR
            << '.' << SPDLOG_VER_PATCH << "\nfmt " << FMT_VERSION << "\njemalloc "
            << JEMALLOC_VERSION;
  std::cout << "\nAWS SDK " << AWS_SDK_VERSION_STRING;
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

// As streams, because Arrow can't compress bzip2 in one call.
TEST(Arrow, Compresses) {
  const std::string in(10000, 'x');
  for (auto type : {arrow::Compression::GZIP, arrow::Compression::ZSTD, arrow::Compression::LZ4_FRAME,
                    arrow::Compression::BROTLI, arrow::Compression::BZ2}) {
    auto made = arrow::util::Codec::Create(type);
    ASSERT_TRUE(made.ok()) << made.status();
    auto& codec = **made;
    auto sink = arrow::io::BufferOutputStream::Create();
    ASSERT_TRUE(sink.ok());
    auto packer = arrow::io::CompressedOutputStream::Make(&codec, *sink);
    ASSERT_TRUE(packer.ok()) << codec.name() << packer.status();
    ASSERT_TRUE((*packer)->Write(in.data(), in.size()).ok()) << codec.name();
    ASSERT_TRUE((*packer)->Close().ok()) << codec.name();
    auto packed = (*sink)->Finish();
    ASSERT_TRUE(packed.ok());
    EXPECT_LT((*packed)->size(), 1000) << codec.name();
    auto unpacker = arrow::io::CompressedInputStream::Make(&codec, std::make_shared<arrow::io::BufferReader>(*packed));
    ASSERT_TRUE(unpacker.ok()) << codec.name() << unpacker.status();
    auto out = (*unpacker)->Read(in.size() + 1);
    ASSERT_TRUE(out.ok()) << codec.name() << out.status();
    EXPECT_EQ(in, (*out)->ToString()) << codec.name();
  }
}

// Snappy is the other way round: Arrow has no streams for it.
TEST(Arrow, CompressesSnappy) {
  const std::string in(10000, 'x');
  auto made = arrow::util::Codec::Create(arrow::Compression::SNAPPY);
  ASSERT_TRUE(made.ok()) << made.status();
  auto& codec = **made;
  const auto* raw = reinterpret_cast<const uint8_t*>(in.data());
  std::vector<uint8_t> packed(codec.MaxCompressedLen(in.size(), raw));
  auto size = codec.Compress(in.size(), raw, packed.size(), packed.data());
  ASSERT_TRUE(size.ok()) << size.status();
  std::string out(in.size(), ' ');
  auto back = codec.Decompress(*size, packed.data(), out.size(), reinterpret_cast<uint8_t*>(out.data()));
  ASSERT_TRUE(back.ok()) << back.status();
  EXPECT_EQ(in, out);
}

TEST(Arrow, WritesAndReadsIpc) {
  arrow::Int32Builder builder;
  ASSERT_TRUE(builder.AppendValues({1, 2, 3}).ok());
  auto array = builder.Finish();
  ASSERT_TRUE(array.ok());
  auto batch = arrow::RecordBatch::Make(arrow::schema({arrow::field("a", arrow::int32())}), 3, {*array});
  auto sink = arrow::io::BufferOutputStream::Create();
  ASSERT_TRUE(sink.ok());
  auto options = arrow::ipc::IpcWriteOptions::Defaults();
  options.codec = *arrow::util::Codec::Create(arrow::Compression::ZSTD);
  auto writer = arrow::ipc::MakeStreamWriter(*sink, batch->schema(), options);
  ASSERT_TRUE(writer.ok()) << writer.status();
  ASSERT_TRUE((*writer)->WriteRecordBatch(*batch).ok());
  ASSERT_TRUE((*writer)->Close().ok());
  auto reader = arrow::ipc::RecordBatchStreamReader::Open(
      std::make_shared<arrow::io::BufferReader>(*(*sink)->Finish()));
  ASSERT_TRUE(reader.ok()) << reader.status();
  std::shared_ptr<arrow::RecordBatch> out;
  ASSERT_TRUE((*reader)->ReadNext(&out).ok());
  ASSERT_TRUE(out);
  EXPECT_TRUE(out->Equals(*batch));
}

class Echo final : public jetpack::EchoService::Service {
  grpc::Status Say(grpc::ServerContext*, const jetpack::Echo* in, jetpack::Echo* out) override {
    *out = *in;
    out->add_numbers(3);
    return grpc::Status::OK;
  }
};

void CallEcho(const std::shared_ptr<grpc::ServerCredentials>& server_credentials,
              const std::shared_ptr<grpc::ChannelCredentials>& channel_credentials) {
  Echo service;
  int port = 0;
  grpc::reflection::InitProtoReflectionServerBuilderPlugin();
  grpc::ServerBuilder builder;
  builder.AddListeningPort("localhost:0", server_credentials, &port);
  builder.RegisterService(&service);
  auto server = builder.BuildAndStart();
  ASSERT_TRUE(server);
  auto channel = grpc::CreateChannel("localhost:" + std::to_string(port), channel_credentials);
  jetpack::Echo in;
  in.set_text("hello");
  in.add_numbers(2);
  jetpack::Echo out;
  grpc::ClientContext context;
  context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(10));
  const grpc::Status status = jetpack::EchoService::NewStub(channel)->Say(&context, in, &out);
  ASSERT_TRUE(status.ok()) << status.error_message();
  EXPECT_EQ(out.text(), "hello");
  EXPECT_EQ(out.numbers_size(), 2);
  server->Shutdown();
}

TEST(Grpc, CallsAServer) { CallEcho(grpc::InsecureServerCredentials(), grpc::InsecureChannelCredentials()); }

std::string Pem(const std::function<int(BIO*)>& write) {
  std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()), BIO_free);
  EXPECT_EQ(write(bio.get()), 1);
  char* data = nullptr;
  const long size = BIO_get_mem_data(bio.get(), &data);
  return {data, static_cast<size_t>(size)};
}

TEST(Grpc, CallsAServerOverTls) {
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(EVP_RSA_gen(2048), EVP_PKEY_free);
  std::unique_ptr<X509, decltype(&X509_free)> x509(X509_new(), X509_free);
  ASSERT_TRUE(key && x509);
  X509_set_version(x509.get(), 2);
  ASN1_INTEGER_set(X509_get_serialNumber(x509.get()), 1);
  X509_gmtime_adj(X509_getm_notBefore(x509.get()), -3600);
  X509_gmtime_adj(X509_getm_notAfter(x509.get()), 3600);
  X509_set_pubkey(x509.get(), key.get());
  X509_NAME* name = X509_get_subject_name(x509.get());
  X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0);
  X509_set_issuer_name(x509.get(), name);
  X509_EXTENSION* san = X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, "DNS:localhost");
  X509_add_ext(x509.get(), san, -1);
  X509_EXTENSION_free(san);
  ASSERT_GT(X509_sign(x509.get(), key.get(), EVP_sha256()), 0);
  const std::string cert_pem = Pem([&](BIO* b) { return PEM_write_bio_X509(b, x509.get()); });
  const std::string key_pem = Pem(
      [&](BIO* b) { return PEM_write_bio_PrivateKey(b, key.get(), nullptr, nullptr, 0, nullptr, nullptr); });

  grpc::SslServerCredentialsOptions server_options;
  server_options.pem_key_cert_pairs.push_back({key_pem, cert_pem});
  grpc::SslCredentialsOptions channel_options;
  channel_options.pem_root_certs = cert_pem;
  CallEcho(grpc::SslServerCredentials(server_options), grpc::SslCredentials(channel_options));
}

// Takes one gRPC call of any kind and never answers it, so that what an exporter sends can be
// checked without OpenTelemetry's protos.
class CallCatcher {
 public:
  CallCatcher() {
    grpc::ServerBuilder builder;
    builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port_);
    builder.RegisterAsyncGenericService(&service_);
    queue_ = builder.AddCompletionQueue();
    server_ = builder.BuildAndStart();
    service_.RequestCall(&context_, &stream_, queue_.get(), queue_.get(), nullptr);
  }
  ~CallCatcher() {
    if (caught_) context_.TryCancel();
    server_->Shutdown(std::chrono::system_clock::now());
    queue_->Shutdown();
    void* tag = nullptr;
    bool ok = false;
    while (queue_->Next(&tag, &ok)) {
    }
  }
  std::string Method() {
    void* tag = nullptr;
    bool ok = false;
    const auto deadline = std::chrono::system_clock::now() + std::chrono::seconds(5);
    caught_ = queue_->AsyncNext(&tag, &ok, deadline) == grpc::CompletionQueue::GOT_EVENT && ok;
    return caught_ ? context_.method() : "no call";
  }
  template <typename Options>
  Options ExporterOptions() const {
    Options options;
    options.endpoint = "127.0.0.1:" + std::to_string(port_);
    options.use_ssl_credentials = false;
    options.timeout = std::chrono::milliseconds(300);
    return options;
  }

 private:
  int port_ = 0;
  bool caught_ = false;
  grpc::AsyncGenericService service_;
  std::unique_ptr<grpc::ServerCompletionQueue> queue_;
  std::unique_ptr<grpc::Server> server_;
  grpc::GenericServerContext context_;
  grpc::GenericServerAsyncReaderWriter stream_{&context_};
};

// The exporters log that their call failed: CallCatcher does not answer.
TEST(OpenTelemetry, ExportsSpansOverGrpc) {
  CallCatcher server;
  auto provider = trace_sdk::TracerProviderFactory::Create(trace_sdk::SimpleSpanProcessorFactory::Create(
      otlp::OtlpGrpcExporterFactory::Create(server.ExporterOptions<otlp::OtlpGrpcExporterOptions>())));
  provider->GetTracer("test")->StartSpan("span")->End();
  EXPECT_EQ(server.Method(), "/opentelemetry.proto.collector.trace.v1.TraceService/Export");
}

TEST(OpenTelemetry, ExportsMetricsOverGrpc) {
  CallCatcher server;
  metrics_sdk::PeriodicExportingMetricReaderOptions options;
  options.export_interval_millis = std::chrono::milliseconds(1000);
  options.export_timeout_millis = std::chrono::milliseconds(500);
  metrics_sdk::MeterProvider provider;
  provider.AddMetricReader(metrics_sdk::PeriodicExportingMetricReaderFactory::Create(
      otlp::OtlpGrpcMetricExporterFactory::Create(server.ExporterOptions<otlp::OtlpGrpcMetricExporterOptions>()),
      options));
  auto counter = provider.GetMeter("test")->CreateUInt64Counter("count");
  counter->Add(1);
  provider.ForceFlush();
  EXPECT_EQ(server.Method(), "/opentelemetry.proto.collector.metrics.v1.MetricsService/Export");
}

TEST(OpenTelemetry, ExportsLogsOverGrpc) {
  CallCatcher server;
  auto provider = logs_sdk::LoggerProviderFactory::Create(logs_sdk::SimpleLogRecordProcessorFactory::Create(
      otlp::OtlpGrpcLogRecordExporterFactory::Create(
          server.ExporterOptions<otlp::OtlpGrpcLogRecordExporterOptions>())));
  provider->GetLogger("test", "test")->Info("hello");
  EXPECT_EQ(server.Method(), "/opentelemetry.proto.collector.logs.v1.LogsService/Export");
}

// Answers every HTTP request with the same status, and keeps the first request line.
class HttpServer {
 public:
  explicit HttpServer(std::string status) : status_(std::move(status)) {
    listener_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    EXPECT_EQ(bind(listener_, reinterpret_cast<sockaddr*>(&address), size), 0);
    EXPECT_EQ(listen(listener_, 8), 0);
    getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size);
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { Serve(); });
  }
  ~HttpServer() { Stop(); }
  std::string Address() const { return "127.0.0.1:" + std::to_string(port_); }
  std::string FirstRequest() {
    Stop();
    return first_;
  }

 private:
  void Stop() {
    if (!thread_.joinable()) return;
    shutdown(listener_, SHUT_RDWR);
    thread_.join();
    close(listener_);
  }
  void Serve() {
    for (int c = accept(listener_, nullptr, nullptr); c >= 0; c = accept(listener_, nullptr, nullptr)) {
      char buffer[65536];
      const ssize_t n = read(c, buffer, sizeof(buffer));
      const std::string request(buffer, n > 0 ? static_cast<size_t>(n) : 0);
      if (first_.empty()) first_ = request.substr(0, request.find(" HTTP/"));
      const std::string reply = "HTTP/1.1 " + status_ + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      EXPECT_EQ(write(c, reply.data(), reply.size()), static_cast<ssize_t>(reply.size()));
      close(c);
    }
  }
  std::string status_;
  std::string first_;
  int listener_ = -1;
  int port_ = 0;
  std::thread thread_;
};

TEST(OpenTelemetry, ExportsSpansOverHttp) {
  HttpServer server("200 OK");
  otlp::OtlpHttpExporterOptions options;
  options.url = "http://" + server.Address() + "/v1/traces";
  auto provider = trace_sdk::TracerProviderFactory::Create(
      trace_sdk::SimpleSpanProcessorFactory::Create(otlp::OtlpHttpExporterFactory::Create(options)));
  provider->GetTracer("test")->StartSpan("span")->End();
  provider->ForceFlush();
  EXPECT_EQ(server.FirstRequest(), "POST /v1/traces");
}

// Arrow's S3 goes through most of the AWS SDK: signing, the HTTP client and the S3 client.
TEST(Arrow, AsksAnS3Server) {
  HttpServer server("404 Not Found");
  ASSERT_TRUE(arrow::fs::EnsureS3Initialized().ok());
  {
    auto options = arrow::fs::S3Options::FromAccessKey("key", "secret");
    options.region = "us-east-1";
    options.scheme = "http";
    options.endpoint_override = server.Address();
    auto fs = arrow::fs::S3FileSystem::Make(options);
    ASSERT_TRUE(fs.ok()) << fs.status();
    EXPECT_FALSE((*fs)->OpenInputFile("bucket/key").ok());
  }
  EXPECT_EQ(server.FirstRequest(), "HEAD /bucket/key");
  EXPECT_TRUE(arrow::fs::EnsureS3Finalized().ok());
}

TEST(Spdlog, FormatsWithFmt) {
  std::ostringstream out;
  spdlog::logger log("test", std::make_shared<spdlog::sinks::ostream_sink_mt>(out));
  log.set_pattern("%v");
  log.info("{:.1f} {}", 1.25, "MHz");
  log.flush();
  EXPECT_EQ(out.str(), "1.2 MHz\n");
}

// The server's answer is not PostgreSQL's, so libpq gives up and libpqxx reports it.
TEST(Pqxx, AsksAPostgresServer) {
  HttpServer server("200 OK");
  const std::string address = server.Address();
  const auto colon = address.rfind(':');
  const std::string options = "host=" + address.substr(0, colon) + " port=" + address.substr(colon + 1) +
                              " sslmode=disable gssencmode=disable connect_timeout=10";
  EXPECT_THROW(pqxx::connection{options}, pqxx::broken_connection);
  EXPECT_EQ(pqxx::params(1, "two").size(), 2);
}

TEST(YamlCpp, Parses) { EXPECT_EQ(YAML::Load("{a: [1, 2]}")["a"][1].as<int>(), 2); }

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

TEST(AwsSdk, Starts) {
  Aws::SDKOptions options;
  Aws::InitAPI(options);
  Aws::ShutdownAPI(options);
}

}  // namespace
