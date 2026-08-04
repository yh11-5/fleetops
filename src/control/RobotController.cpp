// ============================================================================
// RobotController.cpp — 机器人运动控制实现
//
// 4 种模式 + 安全超时：
//   3 秒无指令自动停车（防止浏览器断连后机器人继续移动）
// ============================================================================

#include "control/RobotController.h"
#include <cmath>
#include <iostream>

namespace fleetops::control {

RobotController::RobotController(
    rclcpp::Publisher<geometry_msgs::msg::Twist>::SharedPtr cmd_pub)
    : cmd_pub_(cmd_pub)
    , last_cmd_time_(rclcpp::Time(0))  // 初始化为 0，第一次 update 自动停车
{
    RCLCPP_INFO(rclcpp::get_logger("controller"),
                "Safety timeout: %.1fs", SAFETY_TIMEOUT_S);
}

void RobotController::setCmd(float linear_x, float angular_z)
{
    mode_ = Mode::TELEOP;
    target_linear_ = linear_x;
    target_angular_ = angular_z;
    last_cmd_time_ = rclcpp::Clock().now();  // 记录指令时间戳

    geometry_msgs::msg::Twist twist;
    twist.linear.x = linear_x;
    twist.angular.z = angular_z;
    cmd_pub_->publish(twist);

    RCLCPP_INFO(rclcpp::get_logger("controller"),
                "TELEOP: v=%.2f ω=%.2f", linear_x, angular_z);
}

void RobotController::startExplore()
{
    mode_ = Mode::EXPLORE;
    target_linear_ = 0.2;
    target_angular_ = 0.3;
    last_cmd_time_ = rclcpp::Clock().now();
    RCLCPP_INFO(rclcpp::get_logger("controller"), "EXPLORE mode started");
}

void RobotController::stop()
{
    mode_ = Mode::IDLE;
    target_linear_ = 0;
    target_angular_ = 0;
    geometry_msgs::msg::Twist twist;
    cmd_pub_->publish(twist);
}

std::string RobotController::currentMode() const
{
    switch (mode_.load()) {
        case Mode::IDLE:    return "idle";
        case Mode::TELEOP:  return "teleop";
        case Mode::EXPLORE: return "explore";
    }
    return "unknown";
}

// update: 周期性更新 + 安全超时检测
void RobotController::update()
{
    // 安全超时检测
    if (mode_ == Mode::TELEOP || mode_ == Mode::EXPLORE) {
        auto now = rclcpp::Clock().now();
        if ((now - last_cmd_time_).seconds() > SAFETY_TIMEOUT_S) {
            mode_ = Mode::IDLE;
            target_linear_ = 0;
            target_angular_ = 0;
            geometry_msgs::msg::Twist twist;
            cmd_pub_->publish(twist);
            RCLCPP_WARN(rclcpp::get_logger("controller"),
                        "Safety timeout: no command for %.1fs, auto-stopped",
                        SAFETY_TIMEOUT_S);
            return;
        }
    }

    if (mode_ == Mode::IDLE) return;

    geometry_msgs::msg::Twist twist;
    if (mode_ == Mode::TELEOP) {
        twist.linear.x = target_linear_;
        twist.angular.z = target_angular_;
    } else if (mode_ == Mode::EXPLORE) {
        twist.linear.x = 0.2;
        twist.angular.z = 0.3;
    }
    cmd_pub_->publish(twist);
}

} // namespace fleetops::control
