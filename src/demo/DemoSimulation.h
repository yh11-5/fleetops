// ============================================================================
// DemoSimulation.h — 独立演示模式仿真引擎
//
// 职责：在无 Webots/无真实机器人的情况下，生成模拟传感器数据
// 让 FleetOps 仪表盘可以在任何 Linux 机器上独立演示。
//
// LIDAR 模拟：射线追踪——360° 射线与 4 面墙和 3 个圆柱障碍物求交
// ============================================================================
#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <random>
#include <cmath>

#include <rclcpp/rclcpp.hpp>
#include <nav_msgs/msg/odometry.hpp>
#include <sensor_msgs/msg/laser_scan.hpp>
#include <std_msgs/msg/string.hpp>

namespace fleetops { namespace demo {

class DemoSimulation {
public:
    // 回调类型——直接对应 FleetOpsNode 的处理函数
    using OdomCallback = std::function<void(nav_msgs::msg::Odometry)>;
    using ScanCallback = std::function<void(sensor_msgs::msg::LaserScan)>;
    using BatteryCallback = std::function<void(std_msgs::msg::String)>;

    DemoSimulation(rclcpp::Node* node, OdomCallback odom_cb,
                   ScanCallback scan_cb, BatteryCallback battery_cb);
    void start();   // 启动 10Hz 定时器
    void stop();    // 停止定时器

private:
    void tick();    // 每帧执行：生成模拟数据 → 调用回调

    rclcpp::Node* node_;
    OdomCallback odom_cb_;
    ScanCallback scan_cb_;
    BatteryCallback battery_cb_;

    rclcpp::TimerBase::SharedPtr timer_;  // 10Hz ROS2 定时器

    // 仿真状态
    double sim_time_{0.0};     // 仿真时钟
    double robot_x_{0.0};      // 机器人 x
    double robot_y_{0.0};      // 机器人 y
    double robot_theta_{0.0};  // 机器人朝向

    // 噪声生成器
    std::mt19937 rng_{42};                         // 固定种子，可重复
    std::normal_distribution<double> noise_{0.0, 0.02};  // 高斯噪声
    std::uniform_real_distribution<double> uni_{0.0, 1.0}; // 均匀分布
};

} // namespace demo
} // namespace fleetops
