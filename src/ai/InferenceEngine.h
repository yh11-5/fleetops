// ============================================================================
// InferenceEngine.h — AI 推理引擎抽象接口 + 三后端工厂
//
// 作用：提供统一的 AI 推理接口，支持三种后端实现。
// FleetOps 的 AI 检测功能通过此引擎完成。
//
// 三类后端（工厂模式）：
//   1. SIMULATED    — 模拟推理（固定返回 person 85% + car 72%），无 GPU 依赖
//   2. ONNX_RUNTIME — ONNX Runtime CPU/GPU 推理（需编译时启用）
//   3. TENSORRT     — NVIDIA TensorRT GPU 推理（企业级实现见 TensorRTEngine.h）
//
// 设计要点：策略模式 + 工厂方法 + 条件编译（优雅降级）。
// ============================================================================
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fleetops::ai {

/// 多维张量（用于模型输入/输出）
struct Tensor {
    std::vector<int64_t> shape;       // 形状: {N, C, H, W} 或 {N, D}
    std::vector<float>   data;        // 数据 (FP32)
    std::string          name;        // 张量名称（ONNX 输入/输出名）

    size_t size() const {
        size_t s = 1;
        for (auto d : shape) s *= d;
        return s;
    }
};

/// 检测结果（目标检测输出）
struct Detection {
    float  x, y, w, h;        // 边界框 (归一化 0-1)
    float  confidence;         // 置信度
    int    class_id;           // 目标类别 ID
    std::string label;         // 类别名称
};

/// 推理结果
struct InferenceResult {
    std::vector<Detection> detections;
    float                  inference_time_ms;  // 推理耗时
    bool                   success{false};
    std::string            error_msg;
};

enum class Backend {
    SIMULATED,       // 模拟模式（无 GPU/模型依赖）
    ONNX_RUNTIME,    // ONNX Runtime (CPU)
    ONNX_CUDA,       // ONNX Runtime (CUDA)
    TENSORRT,        // TensorRT (NVIDIA GPU)
};

/**
 * @brief AI 推理引擎抽象基类。
 *
 * 使用工厂方法 create() 创建具体后端实例。
 * 支持模拟模式（无需安装 ONNX Runtime）和真实推理模式。
 */
class InferenceEngine {
public:
    virtual ~InferenceEngine() = default;

    /// 运行推理
    virtual InferenceResult run(const Tensor& input) = 0;

    /// 获取后端类型
    virtual Backend backend() const = 0;

    /// 获取模型信息
    virtual std::string modelInfo() const { return "unknown"; }

    /// 创建推理引擎实例。
    /// @param model_path ONNX 模型路径（模拟模式下可空）
    /// @param backend    推理后端
    static std::unique_ptr<InferenceEngine> create(
        const std::string& model_path = "",
        Backend backend = Backend::SIMULATED);

protected:
    /// 计时工具
    template<typename Fn>
    static auto timed(Fn&& fn) -> std::pair<decltype(fn()), float> {
        auto t0 = std::chrono::steady_clock::now();
        auto result = fn();
        auto dt = std::chrono::duration_cast<std::chrono::microseconds>(
                      std::chrono::steady_clock::now() - t0).count();
        return {std::move(result), dt / 1000.0f};
    }
};

class SimulatedEngine : public InferenceEngine {
public:
    explicit SimulatedEngine() = default;
    Backend backend() const override { return Backend::SIMULATED; }
    std::string modelInfo() const override { return "Simulated AI (no GPU needed)"; }

    InferenceResult run(const Tensor& input) override
    {
        auto [dummy, ms] = timed([&]() {
            // 模拟推理延迟 ~50ms（与实际模型相当）
            volatile float s = 0;
            for (int i = 0; i < 1000000; i++) s += input.data.empty() ? 1.0f : input.data[i % input.data.size()];
            return s;
        });

        InferenceResult result;
        result.success = true;
        result.inference_time_ms = ms;
        result.detections = {
            {0.5f, 0.5f, 0.3f, 0.3f, 0.85f, 0, "person"},
            {0.8f, 0.3f, 0.2f, 0.2f, 0.72f, 1, "car"},
        };
        return result;
    }
};

// TensorRTEngine 具体实现在 src/ai/TensorRTEngine.h，仅在 WEBROBOT_USE_TENSORRT 下启用

} // namespace fleetops::ai
