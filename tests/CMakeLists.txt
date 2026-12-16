cmake_minimum_required(VERSION 3.22)
project(docker_jetpack_tests CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Arrow REQUIRED)
find_package(ArrowS3 REQUIRED)
find_package(Protobuf CONFIG QUIET)
if(NOT Protobuf_FOUND)
  find_package(Protobuf REQUIRED)  # Ubuntu's package has no CMake config
endif()
find_package(gRPC REQUIRED)
find_package(opentelemetry-cpp REQUIRED)
find_package(spdlog REQUIRED)
find_package(yaml-cpp REQUIRED)
find_package(GTest REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFTW REQUIRED IMPORTED_TARGET fftw3f)

# The code generators are part of what is tested.
find_program(PROTOC protoc REQUIRED)
find_program(GRPC_PLUGIN grpc_cpp_plugin REQUIRED)
set(gen ${CMAKE_CURRENT_BINARY_DIR})
add_custom_command(
  OUTPUT ${gen}/echo.pb.cc ${gen}/echo.pb.h ${gen}/echo.grpc.pb.cc ${gen}/echo.grpc.pb.h
  COMMAND ${PROTOC} -I ${CMAKE_CURRENT_SOURCE_DIR} --cpp_out=${gen} --grpc_out=${gen}
          --plugin=protoc-gen-grpc=${GRPC_PLUGIN} echo.proto
  DEPENDS echo.proto)

add_executable(test_libs test_libs.cc ${gen}/echo.pb.cc ${gen}/echo.grpc.pb.cc)
target_include_directories(test_libs PRIVATE ${gen})
target_link_libraries(test_libs PRIVATE
  jemalloc
  Arrow::arrow_shared
  ArrowS3::arrow_s3_shared
  GTest::gtest_main
  PkgConfig::FFTW
  gRPC::grpc++
  opentelemetry-cpp::otlp_grpc_exporter
  opentelemetry-cpp::otlp_grpc_log_record_exporter
  opentelemetry-cpp::otlp_grpc_metrics_exporter
  opentelemetry-cpp::otlp_http_exporter
  protobuf::libprotobuf
  spdlog::spdlog
  yaml-cpp)

# Only the cuda image has the AWS SDK itself.
find_package(AWSSDK QUIET COMPONENTS s3)
if(AWSSDK_FOUND)
  target_link_libraries(test_libs PRIVATE ${AWSSDK_LINK_LIBRARIES})
  target_compile_definitions(test_libs PRIVATE HAVE_AWSSDK)
endif()

# Needs a GPU to run, so docker build only compiles it.
find_package(ArrowCUDA QUIET)
if(ArrowCUDA_FOUND)
  set(CMAKE_CUDA_ARCHITECTURES 87)  # Orin
  enable_language(CUDA)
  add_library(kernel STATIC double_all.cu)
  add_executable(test_cuda test_cuda.cc)
  target_link_libraries(test_cuda PRIVATE kernel ArrowCUDA::arrow_cuda_shared Arrow::arrow_shared GTest::gtest_main)
endif()

# Needs a GPU too. Only the full JetPack image has these.
option(WITH_TENSORRT "Test cuDNN and TensorRT" OFF)
if(WITH_TENSORRT)
  find_package(CUDAToolkit REQUIRED)
  add_executable(test_tensorrt test_tensorrt.cc)
  target_link_libraries(test_tensorrt PRIVATE nvinfer cudnn CUDA::cudart GTest::gtest_main)
  # TensorRT uses driver libraries that are only there with --runtime=nvidia, so not during docker build.
  target_link_options(test_tensorrt PRIVATE -Wl,--allow-shlib-undefined)
endif()
