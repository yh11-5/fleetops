// ============================================================================
// main.cpp — FleetOps 启动入口
//
// 功能：
//   1. 解析命令行参数（--port, --demo, --help）
//   2. 初始化 ROS2
//   3. 创建 FleetOpsNode（核心节点）
//   4. 启动 Web 服务器
//   5. 进入 ROS2 事件循环（rclcpp::spin）
//
// 命令行用法：
//   fleetops                     → 端口 8080，连接真实机器人
//   fleetops --demo              → 端口 8080，独立演示模式
//   fleetops --port 9090 --demo  → 端口 9090，独立演示模式
//   fleetops --help              → 显示帮助信息
// ============================================================================

#include "bridge/FleetOpsNode.h"

#include <rclcpp/rclcpp.hpp>

#include <csignal>     // std::signal
#include <iostream>    // std::cout
#include <memory>      // std::shared_ptr

namespace {
    // g_node: 全局共享指针，持有 FleetOpsNode 实例
    // 使用 shared_ptr 确保在信号处理函数中能安全释放
    std::shared_ptr<fleetops::FleetOpsNode> g_node;

    // signalHandler: 优雅关闭节点，避免资源泄漏
    void signalHandler(int) {
        if (g_node) {
            RCLCPP_INFO(rclcpp::get_logger("main"), "Shutting down...");
            // 释放节点（触发析构，清理 DDS 资源和网络连接）
            g_node.reset();
        }
        rclcpp::shutdown();
    }
}

int main(int argc, char* argv[])
{
    // 初始化 ROS2——必须在创建任何 ROS2 对象之前调用
    rclcpp::init(argc, argv);

    uint16_t port = 8080;     // HTTP 服务器端口
    bool demo_mode = false;   // 是否独立演示模式

    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);

        // --port PORT: 设置端口号
        if (arg == "--port" && i + 1 < argc) {
            port = static_cast<uint16_t>(std::stoi(argv[++i]));
        }
        // --demo: 启用独立演示模式
        else if (arg == "--demo") {
            demo_mode = true;
        }
        // --help 或 -h: 显示帮助信息并退出
        else if (arg == "--help" || arg == "-h") {
            std::cout << "FleetOps — Web Robot Control Platform\n\n"
                      << "Usage:\n"
                      << "  fleetops [options]\n\n"
                      << "Options:\n"
                      << "  --port PORT   HTTP server port (default: 8080)\n"
                      << "  --demo        Standalone demo mode (no robot)\n"
                      << "  --help, -h    Show this help\n";
            rclcpp::shutdown();
            return 0;
        }
    }

    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);
    // 忽略 SIGPIPE：客户端断开时向已关闭 socket 写数据不应崩溃服务器
    // （网络服务器标准做法，配合非阻塞写 + 错误码处理）
    std::signal(SIGPIPE, SIG_IGN);

    g_node = std::make_shared<fleetops::FleetOpsNode>(demo_mode);

    std::cout << "\n"
              << "╔══════════════════════════════════════════╗\n"
              << "║     FleetOps — Web Control System       ║\n"
              << "║     http://localhost:" << port << "                ║\n"
              << (demo_mode ?
                 "║     Mode: DEMO (no robot required)       ║\n" :
                 "║     Mode: ROS2 (connect to robot)       ║\n")
              << "╚══════════════════════════════════════════╝\n\n";

    // startServer 内部创建 EventLoop + HttpServer，并启动后台线程运行 epoll 循环
    g_node->startServer(port);

    // rclcpp::spin 阻塞运行，处理 ROS2 回调；调用 rclcpp::shutdown() 时返回
    rclcpp::spin(g_node);

    return 0;
}
