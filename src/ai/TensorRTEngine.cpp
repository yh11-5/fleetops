// ============================================================================
// TensorRTEngine.cpp — 企业级 TensorRT 推理引擎实现
//
// 核心流程：
//   ONNX 模型 → IBuilder 构建引擎 → IExecutionContext 执行推理
//
// 缓存策略：
//   首次运行时：ONNX → TensorRT plan（耗时较长，几分钟）
//   后续运行时：直接加载 plan 文件（秒级启动）
//   模型文件变更时自动重新编译
//
// 性能优化策略：
//   1. FP16 量化：显存减半，带宽减半，加速 ~2x
//   2. INT8 量化：需要校准数据集，加速 ~4x
//   3. 动态形状：支持可变 batch size（需设置 optimization profile）
//   4. CUDA 流：异步推理，与数据预处理流水线重叠
//   5. 批量推理：多张图同时处理，提高 GPU 利用率
// ============================================================================

#include "ai/InferenceEngine.h"
#include "ai/TensorRTEngine.h"

#ifdef WEBROBOT_USE_TENSORRT

#include <algorithm>
#include <cassert>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numeric>

// TensorRT 的所有 API 调用都需要传入 ILogger 实例；最小化实现，只打印 WARNING 及以上级别
class TrtLogger : public nvinfer1::ILogger {
    void log(Severity severity, const char* msg) noexcept override {
        if (severity <= Severity::kWARNING) {
            std::cout << "[TRT] " << msg << std::endl;
        }
    }
};

// 全局单例日志器（TensorRT 要求 logger 在整个程序生命周期内有效）
static TrtLogger g_trt_logger;

// TensorRT 的 getLogger() 函数——各 API 通过此函数获取日志器
nvinfer1::ILogger* getLogger() {
    return &g_trt_logger;
}

namespace fleetops::ai {

// 构造与析构

TensorRTEngine::TensorRTEngine(const std::string& onnx_model_path)
    : onnx_path_(onnx_model_path)
{
    // 自动生成引擎缓存路径：将 .onnx 后缀替换为 .plan
    if (onnx_path_.size() > 5) {
        engine_path_ = onnx_path_.substr(0, onnx_path_.size() - 5) + ".plan";
    } else {
        engine_path_ = onnx_path_ + ".plan";
    }

    // 创建 CUDA 流
    CUDA_CHECK(cudaStreamCreate(&stream_));

    std::cout << "[TensorRT] Engine created for: " << onnx_path_ << "\n";
}

TensorRTEngine::~TensorRTEngine()
{
    // 按依赖顺序反向释放（TensorRT 要求）：上下文 → 引擎 → 运行时 → CUDA 流
    delete context_;
    delete engine_;
    delete runtime_;
    if (stream_) {
        CUDA_CHECK(cudaStreamSynchronize(stream_));
        CUDA_CHECK(cudaStreamDestroy(stream_));
    }
    // CudaBuffer 的 unique_ptr 自动释放 GPU 内存
    std::cout << "[TensorRT] Engine destroyed\n";
}

// build — 从 ONNX 构建 TensorRT 引擎

bool TensorRTEngine::build(Quantization precision, bool use_cache)
{
    precision_ = precision;

    // ★ 缓存策略：如果缓存文件存在且 ONNX 未修改，直接加载
    // 这避免了每次启动都重新编译（编译可能耗时 2-5 分钟）
    if (use_cache) {
        std::ifstream f(engine_path_);
        if (f.good()) {
            // 检查 ONNX 文件修改时间
            struct stat onnx_stat, engine_stat;
            if (stat(onnx_path_.c_str(), &onnx_stat) == 0 &&
                stat(engine_path_.c_str(), &engine_stat) == 0) {
                // 引擎文件比 ONNX 文件新 → 缓存有效
                if (engine_stat.st_mtime >= onnx_stat.st_mtime) {
                    std::cout << "[TensorRT] Loading cached engine: "
                              << engine_path_ << "\n";
                    return loadSerializedEngine(engine_path_);
                }
            }
        }
    }

    // 创建 TensorRT Builder——编译流程入口
    nvinfer1::IBuilder* builder = nvinfer1::createInferBuilder();
    if (!builder) {
        std::cerr << "[TensorRT] Failed to create builder\n";
        return false;
    }

    // 创建 Builder 配置
    nvinfer1::IBuilderConfig* config = builder->createBuilderConfig();
    if (!config) {
        std::cerr << "[TensorRT] Failed to create builder config\n";
        delete builder;
        return false;
    }

    // 根据量化精度设置标志
    uint32_t network_flags = 0;
    switch (precision) {
        case Quantization::FP16:
            // ★ FP16 模式：启用半精度浮点
            // 原理：将 FP32 权重和激活值转换为 FP16
            // 效果：显存减半，计算带宽翻倍，精度损失 < 0.5%
            // 几乎所有现代 GPU 都支持（从 Tesla P100 开始）
            if (builder->platformHasFastFp16()) {
                config->setFlag(nvinfer1::BuilderFlag::kFP16);
                std::cout << "[TensorRT] Using FP16 quantization\n";
            } else {
                std::cout << "[TensorRT] FP16 not supported, falling back to FP32\n";
            }
            break;

        case Quantization::INT8:
            // ★ INT8 模式：需要校准数据集
            // 原理：通过校准数据集统计每层的激活值分布
            //       将 FP32 映射到 INT8（-128 ~ 127）
            // 注意：需要实现 IInt8Calibrator 接口
            if (builder->platformHasFastInt8()) {
                config->setFlag(nvinfer1::BuilderFlag::kINT8);
                std::cout << "[TensorRT] Using INT8 quantization\n";
                // 生产环境需要设置校准器：
                // config->setInt8Calibrator(calibrator);
            } else {
                std::cout << "[TensorRT] INT8 not supported, falling back to FP32\n";
            }
            break;

        case Quantization::FP32:
        default:
            std::cout << "[TensorRT] Using FP32 (baseline)\n";
            break;
    }

    // 设置最大工作空间大小（1GB）
    config->setMemoryPoolLimit(nvinfer1::MemoryPoolType::kWORKSPACE, 1ULL << 30);

    // ★ 构建引擎（核心步骤）
    // buildSerializedNetwork 返回序列化后的引擎（二进制数据）
    // 可以保存到文件实现缓存
    bool build_ok = buildEngine(onnx_path_, *config, precision);

    // 保存引擎到缓存文件
    if (build_ok && use_cache) {
        saveEngine(engine_path_);
    }

    // 清理 Builder 资源
    delete config;
    delete builder;

    if (!build_ok) {
        std::cerr << "[TensorRT] Engine build failed\n";
        return false;
    }

    ready_ = true;
    std::cout << "[TensorRT] Engine built successfully\n";
    return true;
}

// buildEngine — 实际的引擎构建流程

bool TensorRTEngine::buildEngine(const std::string& onnx_path,
                                  nvinfer1::IBuilderConfig& config,
                                  Quantization precision)
{
    // kEXPLICIT_BATCH：显式指定 batch 维度（推荐方式）
    const auto explicit_batch = 1U << static_cast<uint32_t>(
        nvinfer1::NetworkDefinitionCreationFlag::kEXPLICIT_BATCH);

    // 创建构建器和网络
    nvinfer1::IBuilder* builder = nvinfer1::createInferBuilder();
    if (!builder) return false;
    nvinfer1::INetworkDefinition* network = builder->createNetworkV2(explicit_batch);
    if (!network) { delete builder; return false; }

    // 创建 ONNX 解析器，读取 .onnx 并转换为 TensorRT 网络
    nvonnxparser::IParser* parser = nvonnxparser::createParser(*network, getLogger());
    if (!parser) { delete network; delete builder; return false; }

    // 解析 ONNX 文件
    if (!parser->parseFromFile(onnx_path.c_str(),
                               static_cast<int>(nvinfer1::ILogger::Severity::kWARNING))) {
        std::cerr << "[TensorRT] Failed to parse ONNX file: " << onnx_path << "\n";
        delete parser; delete network; delete builder;
        return false;
    }

    // 构建序列化引擎（优化网络并生成推理引擎，可能耗时 1-5 分钟）
    nvinfer1::IHostMemory* serialized = builder->buildSerializedNetwork(*network, config);
    if (!serialized) {
        std::cerr << "[TensorRT] buildSerializedNetwork failed\n";
        delete parser; delete network; delete builder;
        return false;
    }

    // 创建运行时并反序列化引擎
    runtime_ = nvinfer1::createInferRuntime(getLogger());
    if (!runtime_) {
        delete serialized; delete parser; delete network; delete builder;
        return false;
    }

    engine_ = runtime_->deserializeCudaEngine(serialized->data(), serialized->size());
    if (!engine_) {
        std::cerr << "[TensorRT] deserializeCudaEngine failed\n";
        delete serialized; delete parser; delete network; delete builder;
        return false;
    }

    // 创建执行上下文（可创建多个上下文并行推理）
    context_ = engine_->createExecutionContext();
    if (!context_) {
        std::cerr << "[TensorRT] createExecutionContext failed\n";
        delete serialized; delete parser; delete network; delete builder;
        return false;
    }

    // 记录输入/输出张量信息
    input_name_ = engine_->getIOTensorName(0);
    input_dims_ = engine_->getTensorShape(input_name_.c_str());

    // 假设第二个张量是输出
    // 实际项目中应该遍历所有张量找到输出
    output_name_ = engine_->getIOTensorName(1);
    output_dims_ = engine_->getTensorShape(output_name_.c_str());

    // 计算缓冲区大小
    input_size_  = std::accumulate(input_dims_.d, input_dims_.d + input_dims_.nbDims,
                                   1, std::multiplies<int64_t>()) * sizeof(float);
    output_size_ = std::accumulate(output_dims_.d, output_dims_.d + output_dims_.nbDims,
                                    1, std::multiplies<int64_t>()) * sizeof(float);

    // 分配 GPU 缓冲区
    input_buffer_  = std::make_unique<CudaBuffer>(input_size_);
    output_buffer_ = std::make_unique<CudaBuffer>(output_size_);

    // 设置 Profiler
    context_->setProfiler(&profiler_);

    // 清理临时资源
    delete serialized;
    delete parser;
    delete network;
    delete builder;

    return true;
}

// run — 执行同步推理

InferenceResult TensorRTEngine::run(const Tensor& input)
{
    InferenceResult result;

    if (!ready_) {
        result.success = false;
        result.error_msg = "Engine not built yet. Call build() first.";
        return result;
    }

    // ★ 使用 timed() 测量推理耗时（继承自基类）
    auto [status, ms] = timed([&]() -> bool {
        // Step 1: 上传输入数据到 GPU（CPU → GPU）
        input_buffer_->upload(input.data.data(), input_size_);

        // Step 2: 设置 TensorRT 输入/输出张量地址
        context_->setTensorAddress(input_name_.c_str(), input_buffer_->get());
        context_->setTensorAddress(output_name_.c_str(), output_buffer_->get());

        // Step 3: enqueueV3 提交推理任务到 CUDA 流（随后同步等待完成）
        if (!context_->enqueueV3(stream_)) {
            return false;
        }

        // Step 4: 等待推理完成
        CUDA_CHECK(cudaStreamSynchronize(stream_));

        // Step 5: 下载结果到 CPU（GPU → CPU）
        std::vector<float> cpu_output(output_size_ / sizeof(float));
        output_buffer_->download(cpu_output.data(), output_size_);

        // Step 6: ★ 解析模型输出
        // YOLO 输出的标准格式：
        //   [batch, num_detections, 6] 其中 6 = [x, y, w, h, conf, class_id]
        // 这里根据实际输出形状解析
        int num_detections = static_cast<int>(cpu_output[0]);
        int max_detections = output_dims_.d[1];

        for (int i = 0; i < std::min(num_detections, max_detections); ++i) {
            float conf = cpu_output[i * 6 + 4];
            // 过滤低置信度检测
            if (conf < 0.5f) continue;

            Detection det;
            det.x = cpu_output[i * 6 + 0];     // 中心 x（归一化）
            det.y = cpu_output[i * 6 + 1];     // 中心 y
            det.w = cpu_output[i * 6 + 2];     // 宽度
            det.h = cpu_output[i * 6 + 3];     // 高度
            det.confidence = conf;
            det.class_id = static_cast<int>(cpu_output[i * 6 + 5]);
            det.label = "drone";  // 简化标签（生产环境用类别映射表）

            result.detections.push_back(det);
        }

        return true;
    });

    // 填充结果
    result.success = true;
    result.inference_time_ms = ms;

    return result;
}

// runBatch — 批量推理

std::vector<InferenceResult> TensorRTEngine::runBatch(
    const std::vector<Tensor>& inputs)
{
    std::vector<InferenceResult> results;
    results.reserve(inputs.size());

    for (const auto& input : inputs) {
        results.push_back(run(input));
    }

    return results;
}

// benchmark — 性能基准测试

BenchmarkResult TensorRTEngine::benchmark(int num_warmup, int num_iter)
{
    std::vector<float> latencies;
    latencies.reserve(num_iter);

    // 创建随机输入
    Tensor dummy_input;
    dummy_input.shape = {1, 3, 640, 640};
    dummy_input.data.resize(1 * 3 * 640 * 640, 0.5f);

    // ★ 预热（Warmup）
    // GPU 在第一次推理时可能有冷启动延迟
    // 预热若干次让 GPU 达到稳定状态
    for (int i = 0; i < num_warmup; ++i) {
        run(dummy_input);
    }

    // ★ 正式测试
    for (int i = 0; i < num_iter; ++i) {
        auto result = run(dummy_input);
        latencies.push_back(result.inference_time_ms);
    }

    // ★ 统计延迟分布
    std::sort(latencies.begin(), latencies.end());

    BenchmarkResult br;
    br.precision = precision_;
    br.avg_ms = std::accumulate(latencies.begin(), latencies.end(), 0.0f) / num_iter;
    br.p50_ms = latencies[num_iter / 2];
    br.p99_ms = latencies[static_cast<int>(num_iter * 0.99)];
    br.fps = 1000.0f / br.avg_ms;
    br.model_path = engine_path_;

    // 保存结果
    benchmark_results_.push_back(br);

    std::cout << "\n╔══════════════════════════════════════════════╗\n"
              << "║       TensorRT Benchmark Results             ║\n"
              << "╠══════════════════════════════════════════════╣\n"
              << "║ Precision: " << (precision_ == Quantization::FP32 ? "FP32" :
                                     precision_ == Quantization::FP16 ? "FP16" : "INT8")
              << "                         ║\n"
              << "║ Avg:   " << std::setw(8) << br.avg_ms << " ms    FPS: "
              << std::setw(8) << br.fps << "        ║\n"
              << "║ P50:   " << std::setw(8) << br.p50_ms << " ms                    ║\n"
              << "║ P99:   " << std::setw(8) << br.p99_ms << " ms                    ║\n"
              << "╚══════════════════════════════════════════════╝\n\n";

    return br;
}

// 辅助函数

// 获取模型信息字符串
std::string TensorRTEngine::modelInfo() const
{
    std::string info = "TensorRT ";

    switch (precision_) {
        case Quantization::FP32: info += "FP32"; break;
        case Quantization::FP16: info += "FP16"; break;
        case Quantization::INT8: info += "INT8"; break;
    }

    info += " | Input: " + input_name_;
    info += " (" + std::to_string(input_dims_.d[0]) + "x";
    info += std::to_string(input_dims_.d[1]) + "x";
    info += std::to_string(input_dims_.d[2]) + "x";
    info += std::to_string(input_dims_.d[3]) + ")";

    return info;
}

// 获取 Profiling 报告
std::string TensorRTEngine::profilingReport() const
{
    return profiler_.report();
}

// 引擎缓存

bool TensorRTEngine::saveEngine(const std::string& path)
{
    // 将序列化引擎写入文件
    nvinfer1::IHostMemory* serialized = engine_->serialize();
    if (!serialized) return false;

    std::ofstream file(path, std::ios::binary);
    if (!file) {
        std::cerr << "[TensorRT] Cannot write engine to: " << path << "\n";
        delete serialized;
        return false;
    }

    file.write(reinterpret_cast<const char*>(serialized->data()),
               serialized->size());
    file.close();

    std::cout << "[TensorRT] Engine cached: " << path
              << " (" << serialized->size() / (1024 * 1024) << " MB)\n";

    delete serialized;
    return true;
}

bool TensorRTEngine::loadSerializedEngine(const std::string& path)
{
    // 从缓存文件加载序列化引擎
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return false;

    size_t size = file.tellg();
    file.seekg(0, std::ios::beg);

    std::vector<char> buffer(size);
    file.read(buffer.data(), size);
    file.close();

    // 创建运行时并反序列化
    runtime_ = nvinfer1::createInferRuntime(getLogger());
    if (!runtime_) return false;

    engine_ = runtime_->deserializeCudaEngine(buffer.data(), size);
    if (!engine_) return false;

    context_ = engine_->createExecutionContext();
    if (!context_) return false;

    // 获取输入/输出信息（同 buildEngine）
    input_name_ = engine_->getIOTensorName(0);
    input_dims_ = engine_->getTensorShape(input_name_.c_str());
    output_name_ = engine_->getIOTensorName(1);
    output_dims_ = engine_->getTensorShape(output_name_.c_str());

    input_size_ = std::accumulate(input_dims_.d, input_dims_.d + input_dims_.nbDims,
                                   1, std::multiplies<int64_t>()) * sizeof(float);
    output_size_ = std::accumulate(output_dims_.d, output_dims_.d + output_dims_.nbDims,
                                    1, std::multiplies<int64_t>()) * sizeof(float);

    input_buffer_ = std::make_unique<CudaBuffer>(input_size_);
    output_buffer_ = std::make_unique<CudaBuffer>(output_size_);

    ready_ = true;
    return true;
}

bool TensorRTEngine::loadEngine(const std::string& plan_path)
{
    return loadSerializedEngine(plan_path);
}

// 工厂函数

std::unique_ptr<InferenceEngine> createTensorRTEngine(const std::string& model_path)
{
    auto engine = std::make_unique<TensorRTEngine>(model_path);

    // 自动构建引擎（FP16 模式 + 使用缓存）
    if (!engine->build(Quantization::FP16, true)) {
        std::cerr << "[TensorRT] Failed to build engine, falling back\n";
        return nullptr;
    }

    return engine;
}

} // namespace fleetops::ai

#endif // WEBROBOT_USE_TENSORRT
