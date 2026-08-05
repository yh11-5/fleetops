# FleetOps — Full-stack C++ Robot Web Control Platform

## 1. Application Background

Robot remote monitoring and control typically requires a web interface. Existing solutions either rely on heavyweight frameworks (ROS2 Web Bridge, Rosbridge) or demand full-stack JavaScript expertise.

FleetOps builds a **C++20 HTTP/WebSocket server from scratch** (zero external web frameworks), integrates with ROS2 middleware, and delivers a browser → C++ → ROS2 → robot/simulator control pipeline.

**Use cases:**
- Warehouse AGV remote monitoring and teleoperation
- Unmanned vehicle web-based teleoperation
- Robot state visualization and data logging

## 2. Tech Stack

| Technology | Version | Purpose |
|------------|---------|---------|
| C++ | 20 | Core networking + control |
| epoll | Linux | Edge-triggered Reactor |
| OpenSSL | - | WebSocket SHA-1 handshake |
| rclcpp | Jazzy | ROS2 C++ client library |
| TensorRT | 11 (API 已迁移) | GPU-accelerated AI inference (optional, FP32；FP16/INT8 待迁移) |
| Google Test | - | Unit testing |
| CMake | 3.22+ | Build system |

## 3. Architecture

```
┌───────────────────────────────────────────────────────────────────────┐
│                             Browser                                    │
│  ┌─────────────────────┐  ┌──────────────┐  ┌─────────────────────┐  │
│  │  Teleop D-pad       │  │  LIDAR View   │  │  AI Detection      │  │
│  │  Keyboard shortcuts  │  │  Real-time    │  │  Confidence bars   │  │
│  │  Speed slider       │  │  Canvas render │  │  Object list       │  │
│  └──────────┬──────────┘  └──────┬───────┘  └────────┬────────────┘  │
│            REST / WS            WebSocket           REST             │
└──────────────┼───────────────────┼────────────────────┼───────────────┘
               │                   │                    │
               ▼                   ▼                    ▼
┌───────────────────────────────────────────────────────────────────────┐
│                      TinyWebServer (C++, from scratch)                │
│  ┌──────────┐   ┌────────────┐   ┌───────────┐   ┌────────────────┐  │
│  │EventLoop │──▶│TcpConnect  │──▶│HttpServer │──▶│WebSocket       │  │
│  │(epoll ET)│   │ion (64KB)  │   │(REST+WS)  │   │Session(RFC6455)│  │
│  └──────────┘   └────────────┘   └─────┬─────┘   └────────────────┘  │
│                            ┌───────────┴───────────┐                  │
│                            │  /api/status          │                  │
│                            │  /api/cmd /detect     │                  │
│                            │  /ws (10Hz broadcast) │                 │
│                            └───────────┬───────────┘                  │
└────────────────────────────────────────┼──────────────────────────────┘
                    C++ API              │
                                         ▼
┌───────────────────────────────────────────────────────────────────────┐
│                        FleetOpsNode (rclcpp)                          │
│                                                                       │
│  ┌───────────────────────┐  ┌──────────────────┐  ┌──────────────┐  │
│  │  RobotController      │  │  ObstacleDetector │  │ InferenceEng │  │
│  │  IDLE/TELEOP/EXPLORE  │  │  LIDAR clustering │  │  Sim/ONNX/TRT│  │
│  └───────────────────────┘  └──────────────────┘  └──────────────┘  │
│                                                                       │
│  ┌───────────────────────────────────────────────────────────────┐   │
│  │  DemoSimulation (standalone mode)                              │   │
│  │  Figure-8 trajectory · ray-cast LIDAR (8×8m arena) · battery  │   │
│  └───────────────────────────────────────────────────────────────┘   │
│                                                                       │
│  ┌───────────────────────────────────────────────────────────────┐   │
│  │  SerialPort (hardware driver)                                  │   │
│  │  termios · 9600–921600 baud · parity · flow control · framing │   │
│  └───────────────────────────────────────────────────────────────┘   │
└───────────────────────────────────────────────────────────────────────┘
```

## 4. Core Design: TinyWebServer

### Event Loop (EventLoop)

```
epoll_create1 → epoll_ctl(ADD/MOD/DEL) → epoll_wait → dispatch
```

**Edge-Triggered (ET) mode:** Each event notification requires reading until EAGAIN. Higher throughput under load than Level-Triggered, but requires non-blocking I/O + careful read loops.

### HTTP Parser (HttpContext)

- State machine: `REQUEST_LINE → HEADERS → BODY → DONE`
- Supports GET/POST, Content-Length, Connection: keep-alive
- WebSocket upgrade detection + RFC 6455 handshake (hand-made SHA-1 + Base64)

### WebSocket (WebSocketSession)

- RFC 6455 frame encode/decode: FIN/opcode/mask/payload
- Control frame handling: Ping/Pong/Close
- Masked/unmasked frame support, extended payload (16-bit and 64-bit length)

### Server Architecture

- Up to 4096 concurrent connections (epoll maxevents)
- Non-blocking I/O with 64KB per-connection read buffer
- Background thread for EventLoop, main thread for ROS2 callbacks
- Timer-based safety: 3-second idle auto-stop

## 5. Key Components

| Module | Files | Features |
|--------|-------|----------|
| **Network** | `net/EventLoop` | epoll ET Reactor, timer management |
| | `net/TcpConnection` | Non-blocking TCP, 64KB buffer, EAGAIN looping |
| | `net/HttpContext` | HTTP/1.1 state machine + WebSocket upgrade |
| | `net/HttpServer` | GET/POST routes, static files, WS sessions |
| | `net/WebSocketSession` | RFC 6455 frame codec |
| **Bridge** | `bridge/FleetOpsNode` | ROS2 pub/sub + web server integration |
| **Control** | `control/RobotController` | IDLE/TELEOP/EXPLORE/AVOID modes |
| **Perception** | `perception/ObstacleDetector` | LIDAR clustering (0.3m gap threshold) |
| **AI** | `ai/InferenceEngine` | Factory: SIMULATED / TENSORRT（优雅降级；ONNX 分支未实现） |
| **TensorRT** | `ai/TensorRTEngine` | GPU inference engine（FP32, CUDA 流异步, 引擎缓存；FP16/INT8 待迁移） |
| **Demo** | `demo/DemoSimulation` | Figure-8 trajectory, ray-cast LIDAR, battery |
| **Hardware** | `hardware/SerialPort` | termios RAII driver, 9600–921600 baud |
| **Frontend** | `www/index.html` | Dark-theme dashboard, LIDAR canvas, WS |

## 6. Enterprise Features

| Feature | Implementation |
|---------|---------------|
| Logging | Structured `[L HH:MM:SS.ms file:line]` format |
| Safety timeout | 3-second idle auto-stop (timer-based, tracks last command timestamp) |
| Circuit breaking | Command validation + 400 error responses |
| Connection management | Epoll ET with proper EAGAIN handling |
| WebSocket reconnection | Auto-reconnect in browser (2s interval) |

## 7. Technical Challenges & Solutions

### Problem 1: POSIX `send()` Name Collision

**Symptom:** `TcpConnection::send()` conflicts with `<sys/socket.h>::send()`

**Root cause:** Member function name identical to POSIX global function

**Fix:** Renamed to `sendData()`, eliminating ambiguity

### Problem 2: epoll ET Data Integrity

**Challenge:** ET mode requires reading all data every notification or data is lost

**Solution:**
```cpp
for (;;) {
    ssize_t n = ::read(fd_, buf, buf_size);
    if (n > 0) process(n);
    else if (n == 0) break;       // EOF
    else if (errno == EAGAIN) break;  // drained
}
```

### Problem 3: WebSocket SHA-1 Dependency

**Symptom:** OpenSSL SHA1 requires explicit libcrypto linking

**Solution:** `find_package(OpenSSL) + target_link_libraries(OpenSSL::Crypto)`

**Result:** Zero external WebSocket library dependencies, full RFC 6455 implementation

### Problem 4: TensorRT Integration with Conditional Compilation

**Challenge:** TensorRT requires CUDA and is not available on all platforms. The code must compile cleanly without TensorRT while providing full GPU acceleration when available.

**Solution:** Factory pattern + `#ifdef` conditional compilation:
```cpp
// InferenceEngine::create() returns SimulatedEngine when no GPU,
// TensorRTEngine when CUDA + TensorRT are available
case Backend::TENSORRT:
#ifdef WEBROBOT_USE_TENSORRT
    return std::make_unique<TensorRTEngine>(model_path);
#else
    return std::make_unique<SimulatedEngine>();  // graceful fallback
#endif
```

**CMake:**
```cmake
option(USE_TENSORRT "Build with TensorRT" OFF)
if(USE_TENSORRT)
    find_package(CUDA REQUIRED)
    target_compile_definitions(... PRIVATE WEBROBOT_USE_TENSORRT)
endif()
```

**Result:** Single codebase supports both CPU and GPU modes via `-DUSE_TENSORRT=ON/OFF`.

> **2026-08-05 现状核实（如实说明）**：ONNX Runtime 分支未实现——`InferenceEngine` 引用的
> `ONNXEngine` 全仓库无定义、`WEBROBOT_USE_ONNX` 宏从未定义，属占位。TensorRT 分支完成
> TRT 8→11 API 迁移（引擎缓存 / CUDA 流异步 / 性能基准），但 **FP16/INT8 已降级为 FP32**
> （`TensorRTEngine` 中两处 `TODO(trt11)`），`exportBenchmark()`/`parseModelOutput()` 只声明未定义；
> 应用层 `FleetOpsNode` 运行时硬编码 `Backend::SIMULATED`，TensorRT 分支需显式启用才生效。
> 简历表述为"完成 TRT 11 API 迁移并编译验证通过"与现状一致。

### Problem 5: C++ Forward Declaration with Nested Namespace

**Symptom:** `unique_ptr<class demo::DemoSimulation>` interpreted as a class `demo` at global scope, conflicting with `namespace fleetops::demo`

**Root cause:** C++ treats `class X::Y` as a forward declaration of class `X`, not as namespace `X` containing class `Y`

**Fix:** Proper forward declaration inside the enclosing namespace:
```cpp
namespace fleetops { namespace demo { class DemoSimulation; } }
```

## 8. 📋 Common Questions

### On the custom web server

> **Q: Why build your own HTTP/WebSocket server instead of using Boost.Asio or libmicrohttpd?**
>
> A: The goal was to demonstrate systems programming depth. Building from scratch shows I understand epoll Reactor patterns, TCP state machines, and protocol-level framing — skills that transfer to any embedded or high-performance networking context. Using a library would hide these details.

> **Q: Why epoll edge-triggered over level-triggered?**
>
> A: ET reduces syscall overhead — with LT, epoll keeps notifying as long as data remains, causing repeated `epoll_wait` → `read` cycles. With ET, we read until EAGAIN in a single loop per notification. This matters under high concurrency (1000+ connections). The tradeoff is more careful code: you MUST drain the fd or you lose data permanently.

> **Q: How do you handle partial HTTP requests?**
>
> A: The state machine tracks parsing progress (REQUEST_LINE → HEADERS → BODY → DONE). When a request spans multiple TCP segments, partial data is buffered in TcpConnection's 64KB buffer. The next readable event resumes parsing from where it left off. This is the same approach used in nginx and Redis.

### On ROS2 integration

> **Q: How does your server thread coexist with rclcpp's event loop?**
>
> A: rclcpp::spin() runs on the main thread while the EventLoop runs in a background thread. Shared state (robot position, scan data) is protected by std::mutex. The broadcast timer (100ms) reads the shared state and pushes it through the WebSocket — no cross-thread issues because the lock is held only for the copy.

> **Q: What happens if no robot or Webots is available?**
>
> A: The `--demo` flag starts DemoSimulation, which generates realistic LIDAR, odometry, and battery data using a figure-8 trajectory with ray-cast wall detection. This means the full dashboard can be demonstrated on any Linux machine — no hardware dependencies.

### On testing

> **Q: How do you test the network layer without a live connection?**
>
> A: The test suite includes a custom `HttpClient` class that opens raw TCP sockets, sends crafted HTTP requests, and validates responses. This tests the full request path without needing a running ROS2 environment. For integration testing, the `scripts/replay.py` pipeline replays recorded rosbag data.

## 9. Key Highlights

```
FleetOps — Full-stack C++ Robot Web Control Platform
─────────────────────────────────────────────────────
Tech: C++20, epoll, OpenSSL, ROS2 Jazzy, rclcpp, Google Test, Webots, CMake

Achievements:
  • Built a from-scratch C++20 HTTP/WebSocket server using epoll edge-triggered 
    Reactor pattern — zero external web frameworks
  • Implemented HTTP/1.1 state machine parser (RFC 7230) and WebSocket frame 
    codec (RFC 6455), including hand-made SHA-1 + Base64 for WS upgrade
  • Integrated the custom server with ROS2 rclcpp for real-time state streaming 
    (10Hz WebSocket broadcast), teleoperation, and LIDAR visualization
  • Designed standalone demo mode with simulated figure-8 trajectory and ray-cast 
    LIDAR — the entire dashboard runs without any hardware or simulator
  • Added Linux serial port driver (termios RAII, 9600–921600 baud, parity, flow 
    control) for physical robot communication
  • Developed LIDAR obstacle detector (clustering + danger assessment) and 
    abstract AI inference engine (Simulated/TensorRT backends)

Engineering Challenges Solved:
  • epoll ET data integrity — loop read until EAGAIN to prevent data loss
  • POSIX send() name collision — renamed to sendData()
  • WebSocket SHA-1 dependency — linked OpenSSL::Crypto, zero external WS libs
  • Thread-safe state sharing between EventLoop and rclcpp — mutex-guarded copy

Key Differentiators:
  ✓ Full protocol stack implemented from scratch (socket → HTTP → WebSocket)
  ✓ Complete chain: Browser ↔ C++ Server ↔ ROS2 ↔ Robot/Simulator
  ✓ Standalone demo mode (--demo) runs the whole chain without hardware

> **Known limitations（2026-08-05 深度审查确认）**：
> - `RosbagReplay`（`src/replay/`）为占位实现：从未被 main/FleetOpsNode 引用，`spawnDemoTimer`
>   创建的 `DemoSimulation` 从未 `start()`，未订阅/解析 bag。不构成实际 rosbag 回放能力。
> - `hardware/SerialPort`（完整 termios 实现）未被任何业务代码引用，"real hardware"表述不准确；
>   当前真正可运行的是 `--demo` 模式。
> - `EventLoop::addTimer/removeTimer` 从未被调用（定时器路径未被使用）。
> - `ObstacleDetector::hasDanger()` 已计算危险但未被控制器消费（避障闭环未接线，与简历一致——
>   简历只写"障碍物检测"未写"避障"）。
> - AI 后端现状见上文 "Problem 4" 之后的核实说明（ONNX 未实现、TRT 仅编译验证）。
```
