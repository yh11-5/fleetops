<p align="center">
  <h1 align="center">FleetOps</h1>
  <p align="center">
    Full-stack C++ robot web control platform — epoll HTTP/WS server + ROS2
    <br>
    <img src="https://img.shields.io/badge/C%2B%2B-20-blue?style=flat-square">
    <a href="https://github.com/yh11-5/fleetops/actions"><img src="https://github.com/yh11-5/fleetops/actions/workflows/ci.yml/badge.svg"></a>
    <img src="https://img.shields.io/badge/license-MIT-blue?style=flat-square">
  </p>
</p>

A from-scratch C++20 epoll edge-triggered HTTP/WebSocket server (zero external web frameworks) integrated with ROS2 rclcpp for real-time robot teleoperation. Features a standalone demo mode that generates simulated sensor data — no Webots or robot hardware required.

## Features

| Feature | Description |
|---------|-------------|
| **Custom Web Server** | epoll ET Reactor · HTTP/1.1 state machine · WebSocket RFC 6455 — all from scratch |
| **ROS2 Integration** | rclcpp node · `/odom`, `/scan`, `/battery` · `/cmd_vel`, `/goal_pose` |
| **Standalone Demo** | `--demo` flag generates realistic LIDAR, odometry, battery data — zero dependencies |
| **LIDAR Visualization** | Real-time ray-traced scan rendering in browser canvas |
| **Obstacle Detection** | LIDAR clustering with danger assessment |
| **AI Inference** | Abstract engine with Simulated / ONNX Runtime / TensorRT backends |
| **Rosbag Recording** | `scripts/record.py` — record all robot topics to MCAP files |

## Quick Start

```bash
# Standalone demo (no robot / simulator required)
source /opt/ros/jazzy/setup.bash
colcon build --packages-select fleetops
./build/fleetops/fleetops --demo
# → Open http://localhost:8080
```

```bash
# With Webots simulator
source/opt/ros/jazzy/setup.bash
webots worlds/warehouse.wbt
ros2 run fleetops fleetops
# → Open http://localhost:8080
```

```bash
# Rosbag recording
python3 scripts/record.py --bag my_session
```

## Architecture

```
Browser (Dashboard)
  │
  ├── REST: /api/cmd, /api/status, /api/detect
  └── WebSocket: 10Hz state + LIDAR stream
        │
  ┌────▼────────────────────────────────────┐
  │  TinyWebServer (C++, no external deps)  │
  │  ┌──────────┐  ┌───────────┐  ┌──────┐ │
  │  │ EventLoop│→│TcpConn   │→│HttpSvr│ │
  │  │(epoll ET)│  │(nonblock)│  │(REST) │ │
  │  └──────────┘  └───────────┘  └──┬───┘ │
  └──────────────────────────────────┼─────┘
                                     │
  ┌──────────────────────────────────▼─────┐
  │  FleetOpsNode (ROS2 rclcpp)           │
  │  ┌──────────────────────────────────┐ │
  │  │ RobotController · ObstacleDetect │ │
  │  │ InferenceEngine (ONNX/TensorRT)  │ │
  │  │ DemoSimulation (standalone mode) │ │
  │  └──────────────────────────────────┘ │
  └────────────────────────────────────────┘
```

## Project Structure

```
src/
├── net/                  Network core (from scratch)
│   ├── EventLoop        epoll ET Reactor (max 4096 fds)
│   ├── TcpConnection    Non-blocking I/O with 64KB buffer
│   ├── HttpContext      HTTP/1.1 state machine + RFC 6455 WS upgrade
│   ├── HttpServer       Routing · static files · WS sessions
│   └── WebSocketSession Frame encode/decode (masked/unmasked)
├── bridge/
│   └── FleetOpsNode     Central ROS2 integration
├── control/
│   └── RobotController  IDLE · TELEOP · EXPLORE · AVOID
├── perception/
│   └── ObstacleDetector LIDAR clustering (0.3m gap threshold)
├── ai/
│   └── InferenceEngine  Factory: SIMULATED · ONNX_RUNTIME · TENSORRT
├── demo/
│   └── DemoSimulation   Figure-8 trajectory · ray-cast LIDAR · battery sim
├── www/
│   └── index.html       Dark-theme dashboard · LIDAR canvas · WebSocket
└── scripts/
    └── record.py        Rosbag recording helper
```

## Performance

Load-tested in `--demo` mode on this machine (2026-08-05, loopback, see
[docs/PERF_BENCHMARKS.md](docs/PERF_BENCHMARKS.md)):

- **HTTP**: 1000 concurrent `GET /api/status` — 1000/1000 success, P50 ≈ 7ms, P99 ≈ 25–36ms.
- **WebSocket**: 2000 concurrent long-lived connections all kept active, receiving ~8 msg/s each (change-detection deduped 10Hz broadcasts).

Testing surfaced and fixed two high-concurrency bugs (WS handshake OOB read in the
Accept computation, and a use-after-free + unsynchronized vector access between the
ROS broadcast thread and the event-loop thread) — details in the perf log.

## Key Achievements

- "Built a full-stack robot control system integrating a custom C++20 epoll-based HTTP/WebSocket server with ROS2 middleware, LIDAR perception, and AI inference."
- "Designed a standalone demo mode enabling the complete dashboard to run and be demonstrated without any hardware or simulator dependencies."
- "Implemented HTTP/1.1 (RFC 7230) and WebSocket (RFC 6455) protocols from scratch — zero external web frameworks."
- "Real-time LIDAR ray-cast visualization with obstacle clustering and danger assessment at 10Hz."

## Tech Stack

C++20 · epoll · OpenSSL · ROS2 Jazzy · Webots · Google Test · CMake

## License

MIT
