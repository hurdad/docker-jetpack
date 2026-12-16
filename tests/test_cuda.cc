// Needs a GPU: docker run --rm --runtime=nvidia <image> /tests/build/test_cuda
#include <arrow/api.h>
#include <arrow/gpu/cuda_api.h>
#include <cuda_runtime_api.h>
#include <gtest/gtest.h>

#include <cstring>
#include <vector>

cudaError_t DoubleInPlace(int* host, int n);

TEST(Cuda, KernelWorksOnHostMemoryInPlace) {
  std::vector<int> data(10000, 21);
  const cudaError_t e = DoubleInPlace(data.data(), static_cast<int>(data.size()));
  ASSERT_EQ(e, cudaSuccess) << cudaGetErrorString(e);
  EXPECT_EQ(data, std::vector<int>(10000, 42));
}

TEST(Cuda, ArrowCopiesToTheDeviceAndBack) {
  auto manager = arrow::cuda::CudaDeviceManager::Instance();
  ASSERT_TRUE(manager.ok()) << manager.status();
  auto context = (*manager)->GetContext(0);
  ASSERT_TRUE(context.ok()) << context.status();
  const char in[] = "to the device and back";
  auto buffer = (*context)->Allocate(sizeof(in));
  ASSERT_TRUE(buffer.ok()) << buffer.status();
  ASSERT_TRUE((*buffer)->CopyFromHost(0, in, sizeof(in)).ok());
  char out[sizeof(in)] = {};
  ASSERT_TRUE((*buffer)->CopyToHost(0, sizeof(out), out).ok());
  EXPECT_STREQ(in, out);
}
