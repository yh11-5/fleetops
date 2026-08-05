// ============================================================================
// InferenceEngine.cpp — AI 推理引擎工厂方法实现
//
// 作用：根据后端类型创建对应的推理引擎实例。
// 这是典型的工厂模式——调用方只需说"我要 TensorRT 后端"，
// 工厂负责选择合适的实现并返回。
//
// 设计要点：
//   1. 优雅降级：TensorRT 不可用时自动回退 SimulatedEngine
//   2. 条件编译：ONNX Runtime 需要 WEBROBOT_USE_ONNX 宏
//   3. 移动语义：返回 unique_ptr，调用方获得独占所有权
// ============================================================================

#include "ai/InferenceEngine.h"
#include "ai/TensorRTEngine.h"   // createTensorRTEngine 声明（TRT 分支）
#include <iostream>

namespace fleetops::ai {

// create: 工厂方法——按后端类型创建推理引擎实例
std::unique_ptr<InferenceEngine> InferenceEngine::create(
    const std::string& model_path,
    Backend backend)
{
    switch (backend) {
        case Backend::SIMULATED:
            return std::make_unique<SimulatedEngine>();

        case Backend::ONNX_RUNTIME:
        case Backend::ONNX_CUDA:
#ifdef WEBROBOT_USE_ONNX
            return std::make_unique<ONNXEngine>(model_path);
#else
            // ONNX 依赖未安装，回退到模拟模式
            return std::make_unique<SimulatedEngine>();
#endif

        // TENSORRT — NVIDIA TensorRT 后端（FP32/FP16/INT8 量化，需 TensorRT 8.x + CUDA 11.x）
        case Backend::TENSORRT:
#ifdef WEBROBOT_USE_TENSORRT
        {
            // 尝试创建 TensorRT 引擎，失败则回退到模拟模式
            auto trt_engine = createTensorRTEngine(model_path);
            if (trt_engine) {
                return trt_engine;
            }
            std::cerr << "[Inference] TensorRT unavailable, falling back to simulated\n";
            return std::make_unique<SimulatedEngine>();
        }
#else
            // TensorRT 未启用：回退到模拟模式（优雅降级，没有 GPU 也能运行）
            return std::make_unique<SimulatedEngine>();
#endif
    }
    // 兜底返回 SimulatedEngine，保证总是有可用的引擎
    return std::make_unique<SimulatedEngine>();
}

} // namespace fleetops::ai
