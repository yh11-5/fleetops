// ============================================================================
// RobotController.h — 机器人运动控制
//
// 3 种控制模式：
//   IDLE    — 停止（发布零速度）
//   TELEOP  — 遥操作（通过 setCmd 直接控制 v, ω）
//   EXPLORE — 自主探索（螺旋路径）
//
// 线程模型：setCmd/startExplore/stop 由网络线程（EventLoop）调用，
// update 由 ROS 广播线程周期调用（FleetOpsNode::broadcastState 10Hz）。
// 共享状态用 atomic 保护，避免数据竞争。
// ============================================================================
#pragma once

#include <atomic>
#include <memory>
#include <string>

#include <rclcpp/rclcpp.hpp>
#include <geometry_msgs/msg/twist.hpp>

namespace fleetops::control {

class RobotController {
public:
    enum class Mode { IDLE, TELEOP, EXPLORE };

    explicit RobotController(
        rclcpp::Publisher<geometry_msgs::msg::Twist>::SharedPtr cmd_pub);

    void setCmd(float linear_x, float angular_z);  // 遥操作指令
    void startExplore();   // 开始自主探索
    void stop();           // 停止
    std::string currentMode() const;
    void update();         // 周期性更新（持续发布速度指令 + 安全超时停车）

private:
    std::atomic<Mode>   mode_{Mode::IDLE};
    std::atomic<float>  target_linear_{0};
    std::atomic<float>  target_angular_{0};
    rclcpp::Publisher<geometry_msgs::msg::Twist>::SharedPtr cmd_pub_;

    // 安全超时：3 秒无指令自动停车（存纳秒，atomic 保证跨线程可见）
    std::atomic<int64_t> last_cmd_ns_{0};
    static constexpr double SAFETY_TIMEOUT_S = 3.0;
};

} // namespace fleetops::control
