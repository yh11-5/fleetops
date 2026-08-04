// ============================================================================
// DemoSimulation.cpp — 独立演示仿真引擎实现
//
// 10Hz 仿真循环，生成三类数据
//
// 1. 里程计 (Odometry)：Lissajous 图形轨迹
//    x = 3·sin(0.3·t), y = 3·sin(0.5·t)
//    这是一个"8 字形"轨迹，能在有限空间内展示多样化的 LIDAR 扫描
//
// 2. 激光扫描 (LaserScan)：360° 射线追踪
//    在 8×8m 的虚拟竞技场中，计算每条射线与 4 面墙和 3 个圆柱的交点
//    加入高斯噪声和 3% 的随机丢点率
//
// 3. 电池状态：模拟缓慢放电（85% 起始，0.5%/s）
// ============================================================================

#include "demo/DemoSimulation.h"
#include <sensor_msgs/msg/laser_scan.hpp>

namespace fleetops { namespace demo {

// 构造函数：接收节点指针和三类数据回调（生成数据后通过回调送出）
DemoSimulation::DemoSimulation(rclcpp::Node* node,
                               OdomCallback odom_cb,
                               ScanCallback scan_cb,
                               BatteryCallback battery_cb)
    : node_(node)
    , odom_cb_(std::move(odom_cb))
    , scan_cb_(std::move(scan_cb))
    , battery_cb_(std::move(battery_cb))
{
}

// start: 启动仿真（创建 10Hz ROS2 定时器，每 100ms 调用 tick()）
void DemoSimulation::start()
{
    RCLCPP_INFO(node_->get_logger(), "DemoSimulation started (10 Hz)");
    timer_ = node_->create_wall_timer(
        std::chrono::milliseconds(100),
        [this]() { tick(); });
}

// stop: 停止仿真（取消定时器并释放）
void DemoSimulation::stop()
{
    if (timer_) {
        timer_->cancel();
        timer_.reset();
    }
}

// tick: 核心仿真循环（10Hz），生成三类模拟数据并回调
void DemoSimulation::tick()
{
    // 时间步长：10Hz = 0.1s/步
    const double dt = 0.1;

    // 运动学：Lissajous 轨迹（x/y 正交频率不同 → 轨迹不重复，覆盖均匀）
    //   x(t) = A * sin(ωx * t), y(t) = A * sin(ωy * t)
    const double A = 3.0, wx = 0.3, wy = 0.5;
    robot_x_ = A * std::sin(wx * sim_time_);
    robot_y_ = A * std::sin(wy * sim_time_);
    // 航向 = 速度方向的反正切（atan2 带象限判断）
    robot_theta_ = std::atan2(A*wy*std::cos(wy*sim_time_),
                              A*wx*std::cos(wx*sim_time_));
    sim_time_ += dt;

    // 里程计数据
    nav_msgs::msg::Odometry odom;
    odom.header.stamp = node_->now();
    odom.header.frame_id = "odom";
    // 位置添加高斯噪声，模拟真实传感器测量
    odom.pose.pose.position.x = robot_x_ + noise_(rng_);
    odom.pose.pose.position.y = robot_y_ + noise_(rng_);
    // 2D 平面运动 → 四元数只需 w/z 分量（绕 Z 轴旋转）
    odom.pose.pose.orientation.w = std::cos(robot_theta_/2);
    odom.pose.pose.orientation.z = std::sin(robot_theta_/2);
    // 速度信息
    odom.twist.twist.linear.x = 0.3 * std::cos(wx*sim_time_);
    odom.twist.twist.angular.z = 0.1 * std::cos(wy*sim_time_);
    // 通过回调把里程计数据传出去（最终进入 FleetOpsNode::onOdometry）
    odom_cb_(odom);

    // 激光扫描数据（射线追踪）
    sensor_msgs::msg::LaserScan scan;
    scan.header.stamp = node_->now();
    scan.header.frame_id = "laser";  // 激光雷达坐标系
    scan.angle_min = -M_PI;           // -180°
    scan.angle_max = M_PI;            // +180°
    scan.angle_increment = M_PI/180;  // 1° 分辨率 → 360 个点
    scan.range_min = 0.1;  scan.range_max = 6.0;
    scan.ranges.resize(360);        // 距离数组
    scan.intensities.resize(360);   // 强度数组

    // 射线追踪主循环：遍历每条射线（每个角度）
    for (int i = 0; i < 360; ++i) {
        double angle = scan.angle_min + i * scan.angle_increment;
        // 射线全局方向 = 相对方向 + 机器人朝向
        double ray_x = std::cos(angle + robot_theta_);
        double ray_y = std::sin(angle + robot_theta_);

        // 射线与轴对齐墙壁的交点；t_min 记录最近交点的距离（初始化为 range_max）
        double t_min = scan.range_max;

        // 内嵌 lambda：计算射线与一面墙的交点（wall_val 为墙位置，is_x_wall 区分垂直/水平墙）
        auto intersect = [&](double wall_val, bool is_x_wall) {
            if (is_x_wall) {
                // 垂直墙：x = wall_val（射线平行于 x 轴时无交点）
                if (std::abs(ray_x) < 1e-10) return;
                // 射线参数化 x(t) = robot_x + t * ray_x，解出 t 并检查交点是否在墙长范围内
                double t = (wall_val - robot_x_) / ray_x;
                if (t > 0.1) {
                    double y = robot_y_ + t * ray_y;
                    if (y >= -4.0 && y <= 4.0 && t < t_min) t_min = t;
                }
            } else {
                // 水平墙：y = wall_val
                if (std::abs(ray_y) < 1e-10) return;
                double t = (wall_val - robot_y_) / ray_y;
                if (t > 0.1) {
                    double x = robot_x_ + t * ray_x;
                    if (x >= -4.0 && x <= 4.0 && t < t_min) t_min = t;
                }
            }
        };
        intersect(-4.0, true);   // 左墙 x=-4
        intersect(4.0, true);    // 右墙 x=4
        intersect(-4.0, false);  // 下墙 y=-4
        intersect(4.0, false);   // 上墙 y=4

        // 3 个圆柱障碍物（中心坐标 + 半径）
        struct Pillar { double x, y, r; };
        static const Pillar pillars[] = {
            {1.5, 1.5, 0.2}, {-1.5, 1.5, 0.25}, {1.5, -1.5, 0.3}
        };
        for (const auto& p : pillars) {
            double dx = p.x - robot_x_, dy = p.y - robot_y_;
            // 点积 dot < 0 → 圆柱在射线后方，忽略
            double dot = dx*ray_x + dy*ray_y;
            if (dot < 0) continue;
            // 射线到圆柱中心的最短距离（勾股定理）；小于半径则相交
            double closest_dist = std::sqrt(dx*dx + dy*dy - dot*dot);
            if (closest_dist < p.r) {
                // 交点参数 t = dot - sqrt(r² - closest²)
                double t = dot - std::sqrt(p.r*p.r - closest_dist*closest_dist);
                if (t > 0.1 && t < t_min) t_min = t;
            }
        }

        // 距离加乘法噪声（高斯噪声缩放），模拟传感器测量误差
        scan.ranges[i] = static_cast<float>(t_min * (1.0 + noise_(rng_)*0.5));
        // 强度：越远越弱（范围 [0, 1]）
        scan.intensities[i] = static_cast<float>(std::max(0.0, 1.0 - t_min/6.0));
        if (uni_(rng_) < 0.03) {  // 3% 丢点率
            scan.ranges[i] = scan.range_max;    // 设为最大值（无效）
            scan.intensities[i] = 0;             // 强度设为 0
        }
    }
    scan_cb_(scan);

    // 电池数据：85% 起始，以 0.5%/s 放电
    double battery_pct = 85.0 - (sim_time_ * 0.5);
    // 电池不降到 10% 以下（保护电池寿命模拟）
    if (battery_pct < 10.0) battery_pct = 10.0;
    std_msgs::msg::String battery;
    battery.data = std::to_string(static_cast<int>(battery_pct)) + "%";
    battery_cb_(battery);
}

}} // namespace fleetops::demo
