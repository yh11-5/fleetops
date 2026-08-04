// ============================================================================
// ObstacleDetector.cpp — LIDAR 聚类障碍物检测
//
// 算法：基于距离差的分簇
//   1. 遍历激光扫描点
//   2. 相邻点距离差 < 0.3m → 同一簇
//   3. 每簇算：中心角度、最近距离、角宽度
//   4. 距离 < 0.5m → dangerous=true
//
// 注意：LaserScan 的 ranges[i] 对应 angle_min + i * angle_increment
// ============================================================================

#include "perception/ObstacleDetector.h"
#include <algorithm>
#include <cmath>

namespace fleetops::perception {

ObstacleDetector::ObstacleDetector() {}

void ObstacleDetector::processScan(const sensor_msgs::msg::LaserScan& scan)
{
    auto new_obstacles = clusterScan(scan);

    // 互斥保护：聚类结果移动赋值给共享的 obstacles_
    std::lock_guard<std::mutex> lock(mtx_);
    obstacles_ = std::move(new_obstacles);
}

// getObstacles: 获取障碍物列表（线程安全，返回拷贝）
std::vector<Obstacle> ObstacleDetector::getObstacles() const
{
    std::lock_guard<std::mutex> lock(mtx_);
    return obstacles_;  // 返回拷贝，调用方与内部数据无竞争
}

// hasDanger: 是否存在危险障碍物
bool ObstacleDetector::hasDanger() const
{
    // 最近障碍物距离小于危险阈值
    return nearestDistance() < kDangerDist;
}

// nearestDistance: 获取最近障碍物距离
float ObstacleDetector::nearestDistance() const
{
    std::lock_guard<std::mutex> lock(mtx_);
    float nearest = std::numeric_limits<float>::max();  // 初始化为最大值

    for (auto& obs : obstacles_)
        if (obs.distance < nearest) nearest = obs.distance;
    return nearest;
}

// clusterScan: 核心聚类算法——相邻点距离差小于阈值则归入同一簇
std::vector<Obstacle> ObstacleDetector::clusterScan(
    const sensor_msgs::msg::LaserScan& scan)
{
    std::vector<Obstacle> obstacles;

    if (scan.ranges.empty()) return obstacles;  // 无数据则直接返回空列表

    float angle = scan.angle_min;
    size_t i = 0, n = scan.ranges.size();

    while (i < n) {
        // 跳过无效点（超出量程或为 inf/NaN）
        if (scan.ranges[i] < scan.range_min ||
            scan.ranges[i] > scan.range_max ||
            std::isinf(scan.ranges[i]) || std::isnan(scan.ranges[i])) {
            angle += scan.angle_increment; ++i; continue;
        }

        // 开始新簇：以当前点为簇内第一个点
        float cluster_min_dist = scan.ranges[i];
        float start_angle = angle;
        size_t cluster_count = 1;
        ++i; angle += scan.angle_increment;

        // 扩展簇：相邻点距离差 < kClusterGap 时归入同一簇
        while (i < n) {
            float r = scan.ranges[i];
            bool valid = (r >= scan.range_min && r <= scan.range_max &&
                          !std::isinf(r) && !std::isnan(r));
            if (!valid) break;  // 无效点结束当前簇

            // 相邻点距离差超过阈值 → 属于不同物体，结束簇
            if (std::abs(r - scan.ranges[i-1]) > kClusterGap) break;

            if (r < cluster_min_dist) cluster_min_dist = r;
            ++cluster_count;
            ++i; angle += scan.angle_increment;
        }

        // 计算簇的中心角度（几何中心）
        float center_angle = start_angle +
            (cluster_count - 1) * scan.angle_increment * 0.5F;
        Obstacle obs;
        obs.angle = center_angle * 180.0F / static_cast<float>(M_PI);  // 弧度转度
        obs.distance = cluster_min_dist;  // 取簇内最近点距离
        obs.width = cluster_count * scan.angle_increment * 180.0F / M_PI;  // 角宽度（度）
        // 危险标志：最近距离小于危险阈值（0.5m）
        obs.dangerous = (cluster_min_dist < kDangerDist);
        obstacles.push_back(obs);
    }
    return obstacles;
}

} // namespace fleetops::perception
