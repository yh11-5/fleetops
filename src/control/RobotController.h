// ============================================================================
// RobotController.h — 机器人运动控制
//
// 4 种控制模式：
//   IDLE    — 停止（发布零速度）
//   TELEOP  — 遥操作（通过 setCmd 直接控制 v, ω）
//   EXPLORE — 自主探索（螺旋路径）
//   AVOID   — 避障（预留）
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
    void update();         // 周期性更新（持续发布速度指令）

private:
    std::atomic<Mode>   mode_{Mode::IDLE};
    float               target_linear_{0};
    float               target_angular_{0};
    rclcpp::Publisher<geometry_msgs::msg::Twist>::SharedPtr cmd_pub_;

    // 安全超时：3 秒无指令自动停车
    rclcpp::Time last_cmd_time_;
    static constexpr double SAFETY_TIMEOUT_S = 3.0;
};

} // namespace fleetops::control
