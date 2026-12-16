#include <cuda_runtime.h>

__global__ void Double(int* data, int n) {
  for (int i = blockIdx.x * blockDim.x + threadIdx.x; i < n; i += gridDim.x * blockDim.x) data[i] *= 2;
}

// Doubles host memory in place, through cudaHostRegister.
cudaError_t DoubleInPlace(int* host, int n) {
  if (auto e = cudaHostRegister(host, n * sizeof(int), cudaHostRegisterMapped)) return e;
  void* device = nullptr;
  cudaError_t e = cudaHostGetDevicePointer(&device, host, 0);
  if (!e) {
    Double<<<4, 64>>>(static_cast<int*>(device), n);
    e = cudaDeviceSynchronize();
  }
  cudaHostUnregister(host);
  return e;
}
