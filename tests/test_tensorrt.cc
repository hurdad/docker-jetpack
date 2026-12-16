// Needs a GPU: docker run --rm --runtime=nvidia <image> /tests/build/test_tensorrt
#include <NvInfer.h>
#include <cuda_runtime_api.h>
#include <cudnn.h>
#include <gtest/gtest.h>

#include <iostream>
#include <memory>

namespace {

TEST(Cudnn, Starts) {
  cudnnHandle_t handle = nullptr;
  const cudnnStatus_t status = cudnnCreate(&handle);
  ASSERT_EQ(status, CUDNN_STATUS_SUCCESS) << cudnnGetErrorString(status);
  std::cout << "cuDNN " << cudnnGetVersion() << std::endl;
  cudnnDestroy(handle);
}

struct Logger : nvinfer1::ILogger {
  void log(Severity severity, const char* message) noexcept override {
    if (severity <= Severity::kWARNING) std::cout << message << std::endl;
  }
};

// Builds a network of one ReLU, loads it and runs it.
TEST(TensorRt, BuildsAndRunsANetwork) {
  std::cout << "TensorRT " << NV_TENSORRT_MAJOR << '.' << NV_TENSORRT_MINOR << std::endl;
  Logger logger;
  std::unique_ptr<nvinfer1::IBuilder> builder(nvinfer1::createInferBuilder(logger));
  ASSERT_TRUE(builder);
  std::unique_ptr<nvinfer1::INetworkDefinition> network(builder->createNetworkV2(0));
  auto* in = network->addInput("in", nvinfer1::DataType::kFLOAT, nvinfer1::Dims{4, {1, 1, 1, 4}});
  auto* out = network->addActivation(*in, nvinfer1::ActivationType::kRELU)->getOutput(0);
  out->setName("out");
  network->markOutput(*out);
  std::unique_ptr<nvinfer1::IBuilderConfig> config(builder->createBuilderConfig());
  std::unique_ptr<nvinfer1::IHostMemory> plan(builder->buildSerializedNetwork(*network, *config));
  ASSERT_TRUE(plan);

  std::unique_ptr<nvinfer1::IRuntime> runtime(nvinfer1::createInferRuntime(logger));
  std::unique_ptr<nvinfer1::ICudaEngine> engine(runtime->deserializeCudaEngine(plan->data(), plan->size()));
  ASSERT_TRUE(engine);
  std::unique_ptr<nvinfer1::IExecutionContext> context(engine->createExecutionContext());

  const float input[4] = {-1, 2, -3, 4};
  float output[4] = {};
  void* device_in = nullptr;
  void* device_out = nullptr;
  cudaStream_t stream = nullptr;
  ASSERT_EQ(cudaMalloc(&device_in, sizeof(input)), cudaSuccess);
  ASSERT_EQ(cudaMalloc(&device_out, sizeof(output)), cudaSuccess);
  ASSERT_EQ(cudaStreamCreate(&stream), cudaSuccess);
  cudaMemcpy(device_in, input, sizeof(input), cudaMemcpyHostToDevice);
  ASSERT_TRUE(context->setTensorAddress("in", device_in));
  ASSERT_TRUE(context->setTensorAddress("out", device_out));
  ASSERT_TRUE(context->enqueueV3(stream));
  ASSERT_EQ(cudaStreamSynchronize(stream), cudaSuccess);
  cudaMemcpy(output, device_out, sizeof(output), cudaMemcpyDeviceToHost);
  EXPECT_EQ(output[0], 0);
  EXPECT_EQ(output[1], 2);
  EXPECT_EQ(output[2], 0);
  EXPECT_EQ(output[3], 4);
  cudaStreamDestroy(stream);
  cudaFree(device_in);
  cudaFree(device_out);
}

}  // namespace
