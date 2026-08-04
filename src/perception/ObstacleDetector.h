// ============================================================================
// ObstacleDetector.h — LIDAR 障碍物检测
//
// 从 LaserScan 数据中提取障碍物。
// 聚类算法：相邻点距离差 < 0.3m 时视为同一簇。
// 危险阈值：0.5m。
//
// 线程安全：processScan 写 + getObstacles 读 由 mtx_ 保护。
// ============================================================================
#pragma once

#include <cmath>
#include <mutex>
#include <string>
#include <vector>

#include <sensor_msgs/msg/laser_scan.hpp>

namespace fleetops::perception {

struct Obstacle {
    float angle;       // 角度（度，相对机器人朝向）
    float distance;    // 距离（米）
    float width;       // 角宽度（度）
    bool  dangerous;   // 是否在危险距离内
};

class ObstacleDetector {
public:
    ObstacleDetector();
    ~ObstacleDetector() = default;

    void processScan(const sensor_msgs::msg::LaserScan& scan);  // 处理一帧 LIDAR
    std::vector<Obstacle> getObstacles() const;  // 获取障碍物列表（线程安全）
    bool hasDanger() const;                       // 是否有危险障碍物
    float nearestDistance() const;                // 最近障碍物距离

private:
    std::vector<Obstacle> clusterScan(const sensor_msgs::msg::LaserScan& scan);
    std::vector<Obstacle> obstacles_;
    mutable std::mutex    mtx_;

    static constexpr float kDangerDist = 0.5F;   // 危险距离阈值
    static constexpr float kClusterGap = 0.3F;   // 聚类间隙阈值
};

} // namespace fleetops::perception
