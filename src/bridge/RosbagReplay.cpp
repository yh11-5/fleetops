// ============================================================================
// RosbagReplay.cpp — rosbag 数据回放实现
//
// 工作原理：
//   1. 用户用 ros2 bag play 命令播放录制的 rosbag 文件
//   2. rosbag 中的 /odom /scan /battery 数据通过 ROS2 话题发布
//   3. FleetOpsNode 的 ROS2 订阅器接收到这些数据
//   4. 数据通过 broadcastState() 推送到浏览器
//
// 本节点只提供管理接口，实际数据流走 ROS2 话题。
// ============================================================================

#include "bridge/RosbagReplay.h"
#include "demo/DemoSimulation.h"

namespace fleetops {

// 创建一个名为 "rosbag_replay" 的 ROS2 节点
RosbagReplay::RosbagReplay()
    : Node("rosbag_replay")
{
    RCLCPP_INFO(get_logger(), "RosbagReplay node created");
}

// 析构时停止后台任务
RosbagReplay::~RosbagReplay()
{
    stopReplay();
}

// load: 加载 rosbag 路径（当前实现仅保存路径，提示用户用 ros2 bag play 播放）
bool RosbagReplay::load(const std::string& bag_path)
{
    bag_path_ = bag_path;

    RCLCPP_INFO(get_logger(), "Configured for bag: %s", bag_path.c_str());
    RCLCPP_INFO(get_logger(), "Use 'ros2 bag play %s' in another terminal", bag_path.c_str());

    return true;
}

// startReplay: 开始回放（已在回放中则不重复启动）
void RosbagReplay::startReplay()
{
    // exchange(true)：原子地设为 true 并返回旧值；已为 true 说明已在回放中
    if (replaying_.exchange(true)) return;

    // 启动后备的演示仿真（当 rosbag 数据未到达时使用）
    spawnDemoTimer();

    RCLCPP_INFO(get_logger(), "Replay mode active — waiting for rosbag data on ROS2 topics");
}

// stopReplay: 停止回放
void RosbagReplay::stopReplay()
{
    replaying_ = false;
}

// spawnDemoTimer: 创建后备演示仿真
// 当 ROS2 订阅器没有收到数据时，用 DemoSimulation 生成模拟数据，确保仪表盘始终有显示
void RosbagReplay::spawnDemoTimer()
{
    // 传入空回调——实际数据流走 ROS2 话题，DemoSimulation 仅作占位
    demo_sim_ = std::make_unique<demo::DemoSimulation>(
        this,                                     // ROS2 节点指针
        [this](nav_msgs::msg::Odometry) {},       // 空里程计回调
        [this](sensor_msgs::msg::LaserScan) {},   // 空扫描回调
        [this](std_msgs::msg::String) {}           // 空电池回调
    );

    RCLCPP_INFO(get_logger(), "Demo simulation available as fallback for replay");
}

} // namespace fleetops
