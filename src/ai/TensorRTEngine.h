// ============================================================================
// TensorRTEngine.h — 企业级 TensorRT 推理引擎
//
// 功能：
//   1. ONNX → TensorRT 引擎构建（支持 FP32/FP16/INT8）
//   2. 推理执行（同步 + 异步）
//   3. 性能基准测试（可导出 CSV 报表）
//   4. CUDA 内存 RAII 管理
//   5. 模型热加载（运行时切换）
//   6. 算子执行耗时分析（Profiling）
//
// 编译：
//   需要 TensorRT 8.x + CUDA 11.x
//   CMake 中 -DUSE_TENSORRT=ON 启用
//
// 用法：
//   TensorRTEngine engine("model.onnx");
//   engine.build(Quantization::FP16);
//   auto result = engine.run(input_tensor);
// ============================================================================
#pragma once

#include <chrono>
#include <cstdint>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

// TensorRT 和 CUDA 头文件（仅在编译时可用）
// 没有 TensorRT 时，这个类会被条件编译跳过
#ifdef WEBROBOT_USE_TENSORRT
#include <NvInfer.h>              // TensorRT 核心 API
#include <NvInferRuntime.h>       // TensorRT 运行时
#include <cuda_runtime.h>         // CUDA 运行时
#include <cuda_fp16.h>            // FP16 数据类型
#endif

namespace fleetops::ai {

enum class Quantization {
    FP32,    // 单精度浮点（基线，无加速）
    FP16,    // 半精度浮点（~2x 加速，几乎无精度损失）
    INT8,    // 8 位整数量化（~4x 加速，需校准数据集）
};

struct BenchmarkResult {
    Quantization precision;    // 量化精度
    float   avg_ms;            // 平均推理延迟（毫秒）
    float   p50_ms;            // 中位延迟
    float   p99_ms;            // 99 分位延迟
    float   fps;               // 每秒帧数
    float   map_drop;          // 精度损失（相对 FP32）
    std::string model_path;    // 引擎文件路径
};

// TensorRTEngine — 企业级 TensorRT 推理引擎
// 设计原则：
//   1. RAII 管理所有 CUDA/TensorRT 资源
//   2. 错误检查宏确保每个 API 调用都被验证
//   3. 引擎文件缓存避免重复编译
//   4. Profiling 支持记录每算子耗时
//
// 只有在定义了 WEBROBOT_USE_TENSORRT 宏时才编译真实实现
#ifdef WEBROBOT_USE_TENSORRT

// TensorRT 错误检查宏：每个 API 调用后检查返回值，失败则抛出异常
#define TRT_CHECK(call) do { \
    auto trt_status = (call); \
    if (trt_status != nvinfer1::Status::kSUCCESS) { \
        throw std::runtime_error(std::string("TensorRT error: ") + \
            std::to_string(static_cast<int>(trt_status))); \
    } \
} while(0)

#define CUDA_CHECK(call) do { \
    auto cuda_status = (call); \
    if (cuda_status != cudaSuccess) { \
        throw std::runtime_error(std::string("CUDA error: ") + \
            cudaGetErrorString(cuda_status)); \
    } \
} while(0)

// RAII 封装的 CUDA 内存缓冲区——自动管理 GPU 内存分配和释放
class CudaBuffer {
public:
    // 构造函数：分配指定字节数的 GPU 内存
    CudaBuffer(size_t size) : size_(size) {
        if (size > 0) {
            CUDA_CHECK(cudaMalloc(&ptr_, size));
        }
    }

    // 析构函数：自动释放 GPU 内存
    ~CudaBuffer() {
        if (ptr_) cudaFree(ptr_);
    }

    // 禁止拷贝（CUDA 指针不可复制）
    CudaBuffer(const CudaBuffer&) = delete;
    CudaBuffer& operator=(const CudaBuffer&) = delete;

    // 允许移动
    CudaBuffer(CudaBuffer&& other) noexcept : ptr_(other.ptr_), size_(other.size_) {
        other.ptr_ = nullptr;  // 源对象不再拥有指针
        other.size_ = 0;
    }

    // 获取原始 CUDA 指针
    void* get() const { return ptr_; }
    size_t size() const { return size_; }

    // 上传数据到 GPU（CPU → GPU）
    void upload(const void* host_data, size_t size) {
        if (size > size_) size = size_;
        CUDA_CHECK(cudaMemcpy(ptr_, host_data, size, cudaMemcpyHostToDevice));
    }

    // 从 GPU 下载数据（GPU → CPU）
    void download(void* host_data, size_t size) const {
        if (size > size_) size = size_;
        CUDA_CHECK(cudaMemcpy(host_data, ptr_, size, cudaMemcpyDeviceToHost));
    }

private:
    void*  ptr_{nullptr};  // GPU 内存指针
    size_t size_{0};        // 分配大小（字节）
};

// 自定义 Profiler——记录每算子耗时（继承 TensorRT 的 IProfiler）
class Profiler : public nvinfer1::IProfiler {
public:
    // 每层执行前调用
    void reportLayerTime(const char* layer_name, float time_ms) noexcept override {
        // 只记录耗时 > 1ms 的层（过滤掉微不足道的层）
        if (time_ms > 1.0f) {
            layer_times_[layer_name] = time_ms;
        }
    }

    // 获取所有层的耗时报告
    std::string report() const {
        std::string out;
        for (const auto& [name, time] : layer_times_) {
            out += name + std::string(": ") + std::to_string(time) + "ms\n";
        }
        return out;
    }

private:
    std::map<std::string, float> layer_times_;
};

class TensorRTEngine : public InferenceEngine {
public:
    /// 构造函数：传入 ONNX 模型路径
    explicit TensorRTEngine(const std::string& onnx_model_path);

    ~TensorRTEngine() override;

    /// 构建 TensorRT 引擎（ONNX → plan 文件 → 反序列化）
    /// @param precision 量化精度（FP32/FP16/INT8）
    /// @param use_cache 是否缓存引擎文件（下次启动更快）
    /// @return true 表示构建成功
    bool build(Quantization precision = Quantization::FP16, bool use_cache = true);

    /// 加载已缓存的引擎文件（跳过 ONNX 编译）
    bool loadEngine(const std::string& plan_path);

    /// 运行同步推理
    InferenceResult run(const Tensor& input) override;

    /// 批量推理（多张图同时处理，提高吞吐量）
    std::vector<InferenceResult> runBatch(const std::vector<Tensor>& inputs);

    /// 运行性能基准测试
    /// @param num_warmup 预热次数
    /// @param num_iter   测试次数
    BenchmarkResult benchmark(int num_warmup = 50, int num_iter = 500);

    /// 保存基准结果到 CSV
    void exportBenchmark(const std::string& csv_path);

    Backend backend() const override { return Backend::TENSORRT; }

    std::string modelInfo() const override;

    /// 获取最后一层的 Profiling 报告
    std::string profilingReport() const;

private:
    bool buildEngine(const std::string& onnx_path,
                     nvinfer1::IBuilderConfig& config,
                     Quantization precision);
    bool saveEngine(const std::string& path);
    bool loadSerializedEngine(const std::string& path);
    void parseModelOutput(int num_detections, const float* detections,
                          InferenceResult& result);

    nvinfer1::IRuntime*      runtime_{nullptr};   // TensorRT 运行时
    nvinfer1::ICudaEngine*   engine_{nullptr};    // 编译好的引擎
    nvinfer1::IExecutionContext* context_{nullptr}; // 执行上下文

    std::unique_ptr<CudaBuffer> input_buffer_;    // 输入 GPU 缓冲区
    std::unique_ptr<CudaBuffer> output_buffer_;   // 输出 GPU 缓冲区
    cudaStream_t                stream_{nullptr}; // CUDA 流

    std::string input_name_;      // 输入张量名
    std::string output_name_;     // 输出张量名
    nvinfer1::Dims input_dims_;   // 输入形状
    nvinfer1::Dims output_dims_;  // 输出形状
    size_t       input_size_{0};  // 输入字节数
    size_t       output_size_{0}; // 输出字节数

    std::string onnx_path_;       // ONNX 模型路径
    std::string engine_path_;     // 引擎缓存路径
    Quantization precision_{Quantization::FP16};
    bool         ready_{false};   // 引擎是否就绪

    Profiler                 profiler_;
    std::vector<BenchmarkResult> benchmark_results_;
};

// 工厂辅助函数：在 InferenceEngine::create() 中调用
std::unique_ptr<InferenceEngine> createTensorRTEngine(const std::string& model_path);

#endif // WEBROBOT_USE_TENSORRT

} // namespace fleetops::ai
