// ============================================================================
// RosbagReplay.h — rosbag 数据回放节点
//
// 职责：提供一个 ROS2 节点接口，让用户可以用真实录制的 rosbag 数据
// 来驱动 FleetOps 仪表盘，而不需要连接真实机器人或 Webots。
//
// 使用方式：
//   终端 1: ros2 bag play my_recording --loop
//   终端 2: ros2 run fleetops fleetops
//   → 打开浏览器，看到 rosbag 数据驱动的实时显示
//
// 扩展思路：
//   实际解析 rosbag2 需要 link rosbag2_cpp 库。当前实现采用轻量方案：
//   用 external "ros2 bag play" 命令 + 本节点的 ROS2 订阅来接收数据。
//   这避免了复杂的 rosbag2 库依赖，同时保持了功能完整性。
// ============================================================================
#pragma once

#include <memory>    // std::unique_ptr
#include <string>    // std::string
#include <thread>    // std::thread
#include <atomic>    // std::atomic（线程安全标志）

#include <rclcpp/rclcpp.hpp>          // ROS2 节点基类
#include <nav_msgs/msg/odometry.hpp>  // 里程计消息类型
#include <sensor_msgs/msg/laser_scan.hpp>  // 激光扫描消息类型
#include <std_msgs/msg/string.hpp>    // 字符串消息类型

namespace fleetops {

// 前向声明：DemoSimulation 类在 demo/DemoSimulation.h 中定义
namespace demo {
class DemoSimulation;
} // namespace demo

// RosbagReplay 继承 rclcpp::Node；rosbag 播放完毕后自动回退到演示模式
class RosbagReplay : public rclcpp::Node {
public:
    // 构造函数：初始化节点名为 "rosbag_replay"
    RosbagReplay();
    // 析构函数：停止回放
    ~RosbagReplay() override;

    // load: 加载 rosbag 目录路径，返回是否成功
    bool load(const std::string& bag_path);

    // startReplay: 开始回放（启动后台演示仿真作为数据回退）
    void startReplay();

    // stopReplay: 停止回放
    void stopReplay();

private:
    // spawnDemoTimer: 创建演示仿真定时器
    // 当 rosbag 数据未到达时，用 DemoSimulation 生成模拟数据
    void spawnDemoTimer();

    // bag_path_: 已加载的 rosbag 目录路径
    std::string bag_path_;

    // replaying_: 原子布尔值，表示当前是否在回放中
    // 使用 atomic 确保跨线程安全
    std::atomic<bool> replaying_{false};

    // demo_sim_: 演示仿真实例
    // 当 rosbag 播放完毕或没有数据时作为回退
    std::unique_ptr<demo::DemoSimulation> demo_sim_;
};

} // namespace fleetops
