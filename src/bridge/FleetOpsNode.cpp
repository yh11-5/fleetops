// ============================================================================
// FleetOpsNode.cpp — ROS2 + Web 服务器集成实现
//
// 主要功能：
//   1. 构造函数：创建 ROS2 节点 + 选择演示/真实模式
//   2. startServer：创建 HttpServer + 注册路由 + 启动后台线程
//   3. ROS2 回调：接收传感器数据并保存（mutex 保护）
//   4. REST API：将机器人状态暴露为 HTTP JSON 接口
//   5. broadcastState：10Hz 通过 WebSocket 推送状态到浏览器
// ============================================================================

#include "bridge/FleetOpsNode.h"
#include "demo/DemoSimulation.h"

#include <fstream>
#include <map>
#include <sstream>

namespace fleetops {

// 构造函数

FleetOpsNode::FleetOpsNode(bool demo_mode)
    : Node("fleetops_node")
    , demo_mode_(demo_mode)
{
    RCLCPP_INFO(get_logger(), "FleetOps node initializing... (demo_mode=%s)",
                demo_mode_ ? "true" : "false");

    // 创建发布器：向机器人底盘发送速度指令（/cmd_vel）
    cmd_pub_ = create_publisher<geometry_msgs::msg::Twist>("/cmd_vel", 10);
    // 创建发布器：向导航系统发布目标点（/goal_pose）
    goal_pub_ = create_publisher<geometry_msgs::msg::PoseStamped>("/goal_pose", 10);

    // 根据模式选择数据来源
    if (demo_mode_) {
        // 演示模式：用 DemoSimulation 生成模拟数据（tick() 模拟真实 ROS2 订阅者）
        demo_sim_ = std::make_unique<demo::DemoSimulation>(
            this,
            [this](nav_msgs::msg::Odometry odom) {
                onOdometry(std::make_shared<nav_msgs::msg::Odometry>(std::move(odom)));
            },
            [this](sensor_msgs::msg::LaserScan scan) {
                onLaserScan(std::make_shared<sensor_msgs::msg::LaserScan>(std::move(scan)));
            },
            [this](std_msgs::msg::String battery) {
                onBattery(std::make_shared<std_msgs::msg::String>(std::move(battery)));
            });
        // 启动仿真器（创建 ROS2 定时器，10Hz 调用 tick()）
        demo_sim_->start();
        has_odom_ = true;  // 有里程计数据
        has_scan_ = true;  // 有激光扫描数据
    } else {
        // 普通模式：通过 ROS2 订阅真实数据
        odom_sub_ = create_subscription<nav_msgs::msg::Odometry>(
            "/odom", 10,
            std::bind(&FleetOpsNode::onOdometry, this, std::placeholders::_1));
        scan_sub_ = create_subscription<sensor_msgs::msg::LaserScan>(
            "/scan", 10,
            std::bind(&FleetOpsNode::onLaserScan, this, std::placeholders::_1));
        battery_sub_ = create_subscription<std_msgs::msg::String>(
            "/battery", 10,
            std::bind(&FleetOpsNode::onBattery, this, std::placeholders::_1));
    }

    // 创建业务模块：控制器（发布速度指令）+ 障碍物检测 + AI 推理引擎（工厂模式，当前 SIMULATED）
    controller_ = std::make_unique<control::RobotController>(cmd_pub_);
    detector_ = std::make_unique<perception::ObstacleDetector>();
    ai_engine_ = ai::InferenceEngine::create("", ai::Backend::SIMULATED);

    // 10Hz 状态广播定时器：每 100ms 调用一次 broadcastState()
    broadcast_timer_ = create_wall_timer(
        std::chrono::milliseconds(100),
        std::bind(&FleetOpsNode::broadcastState, this));

    RCLCPP_INFO(get_logger(), "FleetOps node ready.");
}

// 析构：清理资源，确保线程安全退出
FleetOpsNode::~FleetOpsNode()
{
    if (demo_sim_) demo_sim_->stop();      // 停止演示仿真
    if (event_loop_) event_loop_->stop();  // 停止 epoll 循环
    if (server_thread_.joinable()) server_thread_.join();  // 等待线程退出
}

// startServer — 创建并启动 Web 服务器
void FleetOpsNode::startServer(uint16_t port)
{
    // 创建 EventLoop（epoll 封装）+ HttpServer（以原始指针传入，HttpServer 不拥有所有权）
    event_loop_ = std::make_unique<net::EventLoop>();
    http_server_ = std::make_unique<net::HttpServer>(event_loop_.get(), port);

    // 注册 REST API 路由
    http_server_->get("/api/status",
        [this](const net::HttpRequest& req) { return handleApiStatus(req); });
    http_server_->get("/api/cmd",
        [this](const net::HttpRequest& req) { return handleApiCmd(req); });
    http_server_->get("/api/set_goal",
        [this](const net::HttpRequest& req) { return handleApiSetGoal(req); });
    http_server_->get("/api/detect",
        [this](const net::HttpRequest& req) { return handleApiDetect(req); });
    http_server_->get("/api/trajectory",
        [this](const net::HttpRequest& req) { return handleApiTrajectory(req); });

    // 注册 WebSocket 端点：客户端通过 ws://host:port/ws 连接
    http_server_->ws("/ws", [this](net::WebSocketSession* session) {
        onWsConnected(session);
    });

    // 设置静态文件目录：优先取环境变量 WEBROBOT_WWW_DIR，否则用编译时默认值
    const char* www_env = std::getenv("WEBROBOT_WWW_DIR");
    if (www_env && www_env[0]) {
        http_server_->setStaticDir(www_env);
    } else {
        http_server_->setStaticDir(WEBROBOT_WWW_DEFAULT);
    }

    // 启动服务器（创建 socket、bind、listen）+ 后台线程运行 epoll 事件循环
    http_server_->start();
    server_thread_ = std::thread([this]() {
        RCLCPP_INFO(get_logger(), "Web server thread started on port %d",
                    http_server_->port());
        event_loop_->loop();  // 阻塞运行，直到 stop()
    });
}

// ROS2 回调 — 在 rclcpp 线程中调用

void FleetOpsNode::onOdometry(const nav_msgs::msg::Odometry::SharedPtr msg)
{
    std::lock_guard<std::mutex> lock(mtx_);
    last_odom_ = *msg;
    has_odom_ = true;  // 标记里程计数据已就绪
}

void FleetOpsNode::onLaserScan(const sensor_msgs::msg::LaserScan::SharedPtr msg)
{
    std::lock_guard<std::mutex> lock(mtx_);
    last_scan_ = *msg;
    last_scan_time_ = std::chrono::steady_clock::now();  // 记录扫描时间戳
    has_scan_ = true;         // 标记激光数据已就绪
    detector_->processScan(*msg);  // 每帧激光数据实时进行障碍物检测
}

void FleetOpsNode::onBattery(const std_msgs::msg::String::SharedPtr msg)
{
    std::lock_guard<std::mutex> lock(mtx_);
    last_battery_ = *msg;
}

// REST API 处理器 — 在 EventLoop 线程中调用

// JSON 转义工具函数：转义特殊字符，使其可安全嵌入 JSON
std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

// GET /api/status — 返回机器人状态 JSON
net::HttpResponse FleetOpsNode::handleApiStatus(const net::HttpRequest&)
{
    std::lock_guard<std::mutex> lock(mtx_);
    std::ostringstream json;
    // 手动构建 JSON（未引入第三方 JSON 库）
    json << "{";
    if (has_odom_) {
        json << "\"pose\":{"
             << "\"x\":" << last_odom_.pose.pose.position.x << ","
             << "\"y\":" << last_odom_.pose.pose.position.y << ","
             << "\"z\":" << last_odom_.pose.pose.position.z
             << "},\"velocity\":{"
             // twist.twist — 速度（线性 + 角速度）
             << "\"linear\":" << last_odom_.twist.twist.linear.x << ","
             << "\"angular\":" << last_odom_.twist.twist.angular.z
             << "},";
    }
    auto obstacles = detector_->getObstacles();
    json << "\"obstacles\":[";
    for (size_t i = 0; i < obstacles.size(); ++i) {
        // 除了第一个元素，前面都加逗号（JSON 数组格式）
        if (i > 0) json << ",";
        json << "{\"angle\":" << obstacles[i].angle
             << ",\"distance\":" << obstacles[i].distance
             << ",\"danger\":" << (obstacles[i].dangerous ? "true" : "false")
             << "}";
    }
    json << "],\"battery\":\"" << jsonEscape(last_battery_.data)
         << "\",\"control_mode\":\""
         << jsonEscape(controller_->currentMode()) << "\"}";
    return net::HttpResponse()
        .setStatus(net::HttpResponse::Status::OK)
        .setBody(json.str(), "application/json");
}

// GET /api/cmd?cmd=forward&speed=0.3 — 发送控制指令
net::HttpResponse FleetOpsNode::handleApiCmd(const net::HttpRequest& req)
{
    std::string cmd = req.query();

    // 局部 lambda：解析 URL 查询参数
    auto parseParam = [&](const std::string& key) -> std::string {
        auto pos = cmd.find(key + "=");
        if (pos == std::string::npos) return "";
        pos += key.size() + 1;
        auto end = cmd.find('&', pos);
        return cmd.substr(pos, end - pos);
    };

    std::string action = parseParam("cmd");
    float speed = 0.3F;  // 默认速度 0.3 m/s
    auto speed_str = parseParam("speed");
    if (!speed_str.empty()) {
        try { speed = std::stof(speed_str); }
        catch (...) { /* 非法 speed 值回退默认，避免网络线程抛异常终止进程 */ }
    }

    if (action == "forward")       controller_->setCmd(speed, 0);
    else if (action == "backward") controller_->setCmd(-speed, 0);
    else if (action == "left")     controller_->setCmd(0, speed);
    else if (action == "right")    controller_->setCmd(0, -speed);
    else if (action == "stop")     controller_->setCmd(0, 0);
    else if (action == "rotate")   controller_->setCmd(0, 0.5);
    else if (action == "explore")  controller_->startExplore();
    else {
        return net::HttpResponse()
            .setStatus(net::HttpResponse::Status::BAD_REQUEST)
            .setBody("{\"error\":\"Unknown command\"}", "application/json");
    }
    return net::HttpResponse()
        .setStatus(net::HttpResponse::Status::OK)
        .setBody("{\"status\":\"ok\"}", "application/json");
}

// GET /api/set_goal?x=1.0&y=2.0 — 设置导航目标点
net::HttpResponse FleetOpsNode::handleApiSetGoal(const net::HttpRequest& req)
{
    auto parseParam = [&](const std::string& key) -> std::string {
        auto q = req.query();
        auto pos = q.find(key + "=");
        if (pos == std::string::npos) return "";
        pos += key.size() + 1;
        auto end = q.find('&', pos);
        return q.substr(pos, end - pos);
    };
    float x = 0, y = 0;
    try {
        auto xs = parseParam("x");
        auto ys = parseParam("y");
        if (xs.empty() || ys.empty()) throw std::invalid_argument("missing param");
        x = std::stof(xs);
        y = std::stof(ys);
    } catch (...) {
        // ★ 参数缺失/非法时回 400，而不是在网络线程抛异常终止进程
        return net::HttpResponse()
            .setStatus(net::HttpResponse::Status::BAD_REQUEST)
            .setBody("{\"error\":\"Invalid goal parameters\"}", "application/json");
    }

    geometry_msgs::msg::PoseStamped goal;
    goal.header.stamp = this->now();
    goal.header.frame_id = "map";
    goal.pose.position.x = x;  goal.pose.position.y = y;
    // 发布导航目标：Nav2 订阅 /goal_pose 话题后开始导航
    goal_pub_->publish(goal);

    return net::HttpResponse()
        .setStatus(net::HttpResponse::Status::OK)
        .setBody("{\"status\":\"goal_set\"}", "application/json");
}

// GET /api/detect — 运行 AI 检测
net::HttpResponse FleetOpsNode::handleApiDetect(const net::HttpRequest&)
{
    ai::Tensor input;
    // 输入张量形状 {batch, channels, H, W}：单张 RGB 224×224 图像
    input.shape = {1, 3, 224, 224};
    input.data.resize(224*224*3, 0.5f);

    auto result = ai_engine_->run(input);

    std::ostringstream json;
    json << "{\"success\":" << (result.success ? "true" : "false")
         << ",\"inference_time_ms\":" << result.inference_time_ms
         << ",\"detections\":[";
    for (size_t i = 0; i < result.detections.size(); ++i) {
        if (i > 0) json << ",";
        auto& d = result.detections[i];
        json << "{\"label\":\"" << d.label
             << "\",\"confidence\":" << d.confidence
             << ",\"bbox\":[" << d.x << "," << d.y << "," << d.w << "," << d.h << "]}";
    }
    json << "]}";

    return net::HttpResponse()
        .setStatus(net::HttpResponse::Status::OK)
        .setBody(json.str(), "application/json");
}

// handleApiTrajectory: 读取 DroneSim 生成的 JSON Lines 轨迹日志，返回给前端展示
net::HttpResponse FleetOpsNode::handleApiTrajectory(const net::HttpRequest&)
{
    // 从 DroneSim 的默认日志路径读取
    std::string log_path = "../drone_sim/data/logs/swarm_attack.jsonl";
    const char* env_path = std::getenv("DRONESIM_LOG_PATH");
    if (env_path && env_path[0]) log_path = env_path;

    std::ifstream file(log_path);
    if (!file) {
        // 尝试备用路径（从 build 目录运行时的路径）
        log_path = "../../drone_sim/data/logs/swarm_attack.jsonl";
        file.open(log_path);
    }
    if (!file) {
        return net::HttpResponse()
            .setStatus(net::HttpResponse::Status::NOT_FOUND)
            .setBody("{\"error\":\"No trajectory data. Run DroneSim first: "
                     "cd src/drone_sim && PYTHONPATH=src python3 src/drone_sim/main.py run swarm_attack\"}",
                     "application/json");
    }

    // 解析 JSON Lines，分组为多架无人机的轨迹
    std::ostringstream json;
    json << "{";
    std::string line;
    std::map<std::string, std::vector<std::string>> drone_paths;

    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') continue;
        // 简单解析：提取 drone_id, x, y, z, speed
        auto id_pos = line.find("\"id\":\"");
        auto type_pos = line.find("\"type\":\"");
        auto x_pos = line.find("\"x\":");
        auto y_pos = line.find("\"y\":");
        if (id_pos == std::string::npos || x_pos == std::string::npos) continue;

        auto id_start = id_pos + 6;
        auto id_end = line.find('"', id_start);
        std::string id = line.substr(id_start, id_end - id_start);

        auto x_start = x_pos + 4;
        auto x_end = line.find(',', x_start);
        std::string x_str = line.substr(x_start, x_end - x_start);

        auto y_start = y_pos + 4;
        auto y_end = line.find_first_of(",}", y_start);
        std::string y_str = line.substr(y_start, y_end - y_start);

        drone_paths[id].push_back("[" + x_str + "," + y_str + "]");
    }
    file.close();

    json << "\"drones\":[";
    bool first_drone = true;
    for (auto& [id, pts] : drone_paths) {
        if (!first_drone) json << ",";
        first_drone = false;
        json << "{\"id\":\"" << id << "\",\"path\":[";
        for (size_t i = 0; i < pts.size(); i += 10) {  // 下采样，每10个点取一个
            if (i > 0) json << ",";
            json << pts[i];
        }
        json << "]}";
    }
    json << "],\"source\":\"DroneSim\",\"timestamp\":" << time(nullptr) << "}";

    return net::HttpResponse()
        .setStatus(net::HttpResponse::Status::OK)
        .setBody(json.str(), "application/json");
}

// WebSocket 处理器

void FleetOpsNode::onWsConnected(net::WebSocketSession* session)
{
    // 发送 JSON 欢迎消息给刚连接的客户端
    session->sendText("{\"event\":\"connected\",\"message\":\"FleetOps ready\"}");
}

void FleetOpsNode::onWsMessage(net::WebSocketSession*, const uint8_t*, size_t, bool)
{
    // WS 消息处理（预留——当前通过 REST API 发送命令）
}

// broadcastState: 10Hz 向所有 WebSocket 客户端广播机器人状态
void FleetOpsNode::broadcastState()
{
    if (!http_server_) return;

    std::lock_guard<std::mutex> lock(mtx_);

    // ★ 周期驱动运动控制器的安全超时检测（3 秒无指令自动驻车）。
    //   此前 update() 从未被调用，安全驻车是死代码——浏览器断连后机器人会
    //   按最后指令一直运动。现在由 10Hz 广播定时器驱动。
    controller_->update();

    // 扫描超时检测：2 秒无新数据则标记扫描过期
    if (has_scan_) {
        auto now_time = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now_time - last_scan_time_).count();
        if (elapsed > SCAN_TIMEOUT_S) {
            has_scan_ = false;
        }
    }

    std::ostringstream json;
    json << "{\"type\":\"state\"";
    if (has_odom_) {
        json << ",\"x\":" << last_odom_.pose.pose.position.x
             << ",\"y\":" << last_odom_.pose.pose.position.y
             << ",\"theta\":" << last_odom_.pose.pose.position.z;
    }
    auto obstacles = detector_->getObstacles();
    json << ",\"obstacles\":" << obstacles.size()
         << ",\"mode\":\"" << controller_->currentMode() << "\"";

    if (has_odom_) {
        json << ",\"vx\":" << last_odom_.twist.twist.linear.x
             << ",\"vy\":" << last_odom_.twist.twist.linear.y
             << ",\"v\":" << std::hypot(last_odom_.twist.twist.linear.x,
                                        last_odom_.twist.twist.linear.y);
    }

    if (has_scan_ && !last_scan_.ranges.empty()) {
        json << ",\"lidar\":[";
        size_t step = last_scan_.ranges.size() / 90;
        if (step < 1) step = 1;
        bool first = true;
        for (size_t i = 0; i < last_scan_.ranges.size(); i += step) {
            if (!first) json << ",";
            first = false;
            json << last_scan_.ranges[i];
        }
        json << "]";
    }
    json << "}";

    // 变化检测：仅当状态变化时才广播
    std::string payload = json.str();
    if (payload == last_broadcast_) return;
    last_broadcast_ = payload;

    http_server_->broadcastWs(payload);
}

} // namespace fleetops
