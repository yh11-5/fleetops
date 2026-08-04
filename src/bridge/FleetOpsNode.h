// ============================================================================
// FleetOpsNode.h — ROS2 + Web 服务器集成节点
//
// 职责：
//   1. ROS2 节点：订阅 /odom /scan /battery，发布 /cmd_vel /goal_pose
//   2. Web 服务器宿主：创建 EventLoop + HttpServer 的后台线程
//   3. 数据中转：ROS2 回调写入共享状态 → broadcastState() 推送到 WebSocket
//   4. REST API：/api/status /api/cmd /api/set_goal /api/detect
//   5. 演示模式：用 DemoSimulation 代替真实 ROS2 数据
//
// 线程模型：
//   主线程：rclcpp::spin() — 处理 ROS2 回调 + 广播定时器
//   后台线程：EventLoop::loop() — epoll_wait 处理 HTTP/WS
//   共享保护：std::mutex mtx_ — 保护 last_odom_ / last_scan_ / last_battery_
//
// 数据流：
//   ROS2 话题 → onOdometry/onLaserScan → mtx_ 保护写入
//   广播定时器(100ms) → broadcastState() → mtx_ 保护读取 → JSON → WebSocket
//   HTTP API → handleApixxx → mtx_ 保护读取 → JSON → HTTP 响应
// ============================================================================
#pragma once

#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <rclcpp/rclcpp.hpp>        // ROS2 C++ 客户端库
#include <geometry_msgs/msg/twist.hpp>
#include <geometry_msgs/msg/pose_stamped.hpp>
#include <sensor_msgs/msg/laser_scan.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <std_msgs/msg/string.hpp>

#include "net/HttpServer.h"
#include "control/RobotController.h"
#include "perception/ObstacleDetector.h"
#include "ai/InferenceEngine.h"

namespace fleetops {

// 前向声明——DemoSimulation 在 demo/DemoSimulation.h 中定义
namespace demo { class DemoSimulation; }

class FleetOpsNode : public rclcpp::Node {
public:
    // demo_mode=true 时用 DemoSimulation，不需要真实 ROS2 数据
    FleetOpsNode(bool demo_mode = false);
    ~FleetOpsNode() override;

    void startServer(uint16_t port = 8080);  // 创建并启动 Web 服务器

private:
    void onOdometry(const nav_msgs::msg::Odometry::SharedPtr msg);
    void onLaserScan(const sensor_msgs::msg::LaserScan::SharedPtr msg);
    void onBattery(const std_msgs::msg::String::SharedPtr msg);

    net::HttpResponse handleApiStatus(const net::HttpRequest& req);  // 机器人状态
    net::HttpResponse handleApiCmd(const net::HttpRequest& req);     // 控制指令
    net::HttpResponse handleApiSetGoal(const net::HttpRequest& req); // 设置导航目标
    net::HttpResponse handleApiDetect(const net::HttpRequest& req);  // AI 检测
    net::HttpResponse handleApiTrajectory(const net::HttpRequest& req); // 无人机轨迹

    void onWsConnected(net::WebSocketSession* session);  // 新 WS 连接
    void onWsMessage(net::WebSocketSession* session,     // WS 消息到达
                     const uint8_t* data, size_t len, bool binary);

    // ★ 核心：10Hz 向所有 WS 客户端广播机器人状态
    void broadcastState();

    bool demo_mode_;                            // 是否演示模式
    std::unique_ptr<net::EventLoop>     event_loop_;    // epoll 事件循环
    std::unique_ptr<net::HttpServer>    http_server_;   // HTTP/WS 服务器
    std::thread                         server_thread_; // EventLoop 运行在此线程
    std::unique_ptr<demo::DemoSimulation> demo_sim_;    // 演示模式仿真

    // ROS2 发布器
    rclcpp::Publisher<geometry_msgs::msg::Twist>::SharedPtr cmd_pub_;
    rclcpp::Publisher<geometry_msgs::msg::PoseStamped>::SharedPtr goal_pub_;

    // ROS2 订阅器（非演示模式时使用）
    rclcpp::Subscription<nav_msgs::msg::Odometry>::SharedPtr        odom_sub_;
    rclcpp::Subscription<sensor_msgs::msg::LaserScan>::SharedPtr    scan_sub_;
    rclcpp::Subscription<std_msgs::msg::String>::SharedPtr          battery_sub_;

    // ★ 线程间共享状态（mutex 保护）
    std::mutex                  mtx_;
    nav_msgs::msg::Odometry     last_odom_;    // 最新里程计
    sensor_msgs::msg::LaserScan last_scan_;    // 最新激光扫描
    std_msgs::msg::String       last_battery_; // 最新电池状态
    bool                        has_odom_{false};  // 是否收到过里程计
    bool                        has_scan_{false};  // 是否收到过扫描
    std::chrono::steady_clock::time_point last_scan_time_;   // 最后扫描时间戳（用于超时检测）
    std::string                 last_broadcast_;   // 上次广播的 JSON（用于变化检测）
    static constexpr double     SCAN_TIMEOUT_S = 2.0;  // 2 秒无扫描数据则标记为过期

    // 业务模块
    std::unique_ptr<control::RobotController>      controller_;
    std::unique_ptr<perception::ObstacleDetector>  detector_;
    std::unique_ptr<ai::InferenceEngine>           ai_engine_;

    // 10Hz 广播定时器
    rclcpp::TimerBase::SharedPtr broadcast_timer_;
};

} // namespace fleetops
