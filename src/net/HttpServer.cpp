// ============================================================================
// HttpServer.cpp — HTTP/1.1 服务端实现
//
// 核心职责：
//   1. 监听端口，接受新连接（onAccept）
//   2. HTTP 请求解析 + 路由分发（onHttpMessage → handleRequest）
//   3. WebSocket 升级处理
//   4. 静态文件服务
//
// 连接生命周期：
//   start() → bind+listen → EventLoop 注册 accept 回调
//     ↓
//   onAccept() → accept4() → 创建 TcpConnection → 注册读回调
//     ↓
//   onHttpMessage() → HttpRequest.feed() 解析请求
//     ├── 解析错误 → 400 + 关闭
//     ├── 未完成 → 等待更多数据
//     ├── WebSocket → 101 升级 + 创建 WebSocketSession
//     └── 普通 HTTP → handleRequest → 返回响应
// ============================================================================

#include "net/HttpServer.h"

#include <arpa/inet.h>     // inet_ntop
#include <fcntl.h>          // fcntl
#include <sys/socket.h>     // socket, bind, listen, accept4
#include <sys/stat.h>       // stat
#include <unistd.h>         // close

#include <algorithm>        // std::remove
#include <cstring>          // strerror
#include <fstream>          // ifstream（读静态文件）
#include <iostream>         // cerr, cout
#include <sstream>

namespace fleetops::net {

HttpServer::HttpServer(EventLoop* loop, uint16_t port)
    : loop_(loop), port_(port)
{
}

HttpServer::~HttpServer()
{
    // 析构顺序很重要：先删 WS 会话（依赖 TcpConnection），再删 TcpConnection（依赖 EventLoop）
    for (auto* ws : ws_sessions_) delete ws;
    for (auto* ws : ws_delete_later_) delete ws;  // 延迟删除队列中未及释放的会话

    for (auto* conn : connections_) delete conn;

    if (listen_fd_ >= 0) ::close(listen_fd_);
}

void HttpServer::get(const std::string& path, HttpHandler handler)
{
    get_handlers_[path] = std::move(handler);
}

void HttpServer::post(const std::string& path, HttpHandler handler)
{
    post_handlers_[path] = std::move(handler);
}

void HttpServer::ws(const std::string& path, WsUpgradeHandler handler)
{
    ws_handlers_[path] = std::move(handler);
}

uint16_t HttpServer::port() const
{
    return port_;
}

// start: 启动服务
// 1. socket() + setsockopt(REUSEADDR) + bind() + listen()
// 2. 将 listen_fd_ 注册到 EventLoop 的读事件
void HttpServer::start()
{
    // 创建非阻塞 TCP socket
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (listen_fd_ < 0) {
        std::cerr << "[HttpServer] socket() failed\n";
        return;
    }

    // SO_REUSEADDR：允许快速重启，不用等 TIME_WAIT 超时
    int opt = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;  // 监听所有网络接口
    addr.sin_port = htons(port_);

    if (::bind(listen_fd_, (sockaddr*)&addr, sizeof(addr)) < 0) {
        std::cerr << "[HttpServer] bind(" << port_ << ") failed: "
                  << std::strerror(errno) << "\n";
        ::close(listen_fd_);
        listen_fd_ = -1;  // 标记为无效
        return;
    }

    // 开始监听，backlog=128
    if (::listen(listen_fd_, 128) < 0) {
        std::cerr << "[HttpServer] listen() failed\n";
        ::close(listen_fd_);
        listen_fd_ = -1;
        return;
    }

    auto self = this;
    // 注册 accept 回调：listen_fd_ 可读（新连接到达）时调用 onAccept
    loop_->addReadFd(listen_fd_, [self]() { self->onAccept(); });

    std::cout << "[HttpServer] Listening on port " << port_ << "\n";
    std::cout << "[HttpServer] Static dir: " << static_dir_ << "\n";
}

// onAccept: 接受新连接（ET 模式：循环 accept4() 直到 EAGAIN）
void HttpServer::onAccept()
{
    // ET 模式：一次性 accept 所有待处理连接，直到 EAGAIN
    for (;;) {
        sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);

        int fd = ::accept4(listen_fd_, (sockaddr*)&peer, &peer_len,
                           SOCK_NONBLOCK);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;  // 没有待处理的连接了
            break;
        }

        auto* conn = new TcpConnection(loop_, fd);
        connections_.push_back(conn);

        auto self = this;
        conn->setMessageCallback([self, conn](void*, const uint8_t* d,
                                               size_t len) {
            self->onHttpMessage(conn, d, len);
        });
        conn->setCloseCallback([self, conn](void*) {
            auto& vec = self->connections_;
            vec.erase(std::remove(vec.begin(), vec.end(), conn), vec.end());
            // ★ 释放连接对象（此前只 erase 不 delete，每次连接关闭泄漏 ~64KB+）；
            //   同时清理关联的 WebSocket 会话（TCP 直接断开时 onWsClose 不会触发）。
            self->onConnClosed(conn);
            delete conn;
        });

        char ip_str[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &peer.sin_addr, ip_str, sizeof(ip_str));
        std::cout << "[HttpServer] New connection from " << ip_str
                  << ":" << ntohs(peer.sin_port) << " (fd=" << fd << ")\n";
    }
}

// onHttpMessage: HTTP 请求处理核心
void HttpServer::onHttpMessage(TcpConnection* conn,
                                const uint8_t* data, size_t len)
{
    // 从连接上下文中获取或创建 HttpRequest 解析器（连接复用时直接复用）
    auto* req = static_cast<HttpRequest*>(conn->context());
    if (!req) {
        req = new HttpRequest();
        conn->setContext(req);
    }

    // 喂数据给解析器；feed() 返回 true 表示解析出一个完整请求。
    // ★ feed() 返回 false 有两种情况：解析错误(ERROR) 或数据不完整(跨 TCP 分片)。
    //   必须区分：只有 ERROR 才回 400 关连接；不完整应等下次回调继续喂。
    //   此前把所有 false 都当解析失败，跨 TCP 分片的请求会被 400 误杀。
    if (!req->feed(data, len)) {
        if (req->state() == HttpRequest::State::ERROR) {
            // 解析错误 → 400 响应 + 关闭连接
            HttpResponse resp;
            resp.setStatus(HttpResponse::Status::BAD_REQUEST);
            resp.setBody("{\"error\":\"Bad Request\"}", "application/json");
            conn->sendData(resp.build());
            conn->setContext(nullptr);
            delete req;
            conn->close();
            return;
        }
        // 数据不完整（请求头/体被拆成多个 TCP 包）→ 等下次回调继续
        return;
    }

    // feed() 返回 true 即 state == DONE，继续处理

    // WebSocket 升级请求
    if (req->isWebSocketUpgrade()) {
        std::string path = req->path();
        auto it = ws_handlers_.find(path);
        if (it != ws_handlers_.end()) {
            // 发送 101 升级响应（含 Sec-WebSocket-Accept）
            std::string upgrade = HttpResponse().buildWebSocketUpgrade(
                req->webSocketKey());
            conn->sendData(upgrade);

            auto* ws = new WebSocketSession(conn);
            auto self = this;
            ws->setMessageCallback(
                [self, ws](void*, const uint8_t* d, size_t l, bool bin) {
                    self->onWsMessage(ws, d, l, bin);
                });
            ws->setCloseCallback([self, ws](void*) {
                self->onWsClose(ws);
            });
            {
                // 与 broadcastWs 的遍历互斥（EventLoop 线程 vs ROS 广播线程）
                std::lock_guard<std::mutex> lock(ws_mutex_);
                ws_sessions_.push_back(ws);
            }

            // 调用用户注册的 WS 处理器（如 FleetOpsNode 的 onWsConnected）
            it->second(ws);

            // 清理：从连接上下文中移除 HttpRequest 对象
            conn->setContext(nullptr);
            delete req;
        } else {
            conn->sendData(HttpResponse()
                .setStatus(HttpResponse::Status::NOT_FOUND)
                .setBody("{\"error\":\"No WS handler\"}", "application/json")
                .build());
            conn->close();
        }
        return;
    }

    // 普通 HTTP 请求
    HttpResponse resp = handleRequest(*req);
    conn->sendData(resp.build());

    // 根据 Connection 头部决定是否复用连接（keep-alive）
    if (!req->keepAlive()) {
        conn->setContext(nullptr);
        delete req;
        conn->close();
    } else {
        req->reset();  // 重置解析器，准备解析下一条请求
    }
}

// handleRequest: 路由分发
HttpResponse HttpServer::handleRequest(const HttpRequest& req)
{
    std::string path = req.path();

    if (req.method() == HttpRequest::Method::GET) {
        // 精确匹配优先
        auto it = get_handlers_.find(path);
        if (it != get_handlers_.end()) {
            return it->second(req);
        }
        // 前缀匹配（如 /api/ 匹配 /api/status）
        for (auto& [prefix, handler] : get_handlers_) {
            if (path.find(prefix) == 0) {
                return handler(req);
            }
        }
    } else if (req.method() == HttpRequest::Method::POST) {
        auto it = post_handlers_.find(path);
        if (it != post_handlers_.end()) {
            return it->second(req);
        }
    }

    // 没有路由匹配 → 尝试静态文件
    return serveStatic(path);
}

// serveStatic: 静态文件服务
HttpResponse HttpServer::serveStatic(const std::string& path)
{
    // 安全检查：防止目录穿越攻击（如 /../../etc/passwd）
    if (path.find("..") != std::string::npos) {
        return HttpResponse()
            .setStatus(HttpResponse::Status::NOT_FOUND)
            .setBody("Not Found");
    }

    std::string filepath = static_dir_;
    // "/" 或空路径 → 默认首页 index.html
    if (path == "/" || path.empty()) {
        filepath += "/index.html";
    } else {
        filepath += path;
    }

    // 检查文件是否存在且是普通文件（S_ISREG 排除目录/符号链接等）
    struct stat st;
    if (::stat(filepath.c_str(), &st) < 0 || !S_ISREG(st.st_mode)) {
        return HttpResponse()
            .setStatus(HttpResponse::Status::NOT_FOUND)
            .setBody("{\"error\":\"Not Found\"}", "application/json");
    }

    std::ifstream file(filepath, std::ios::binary);
    if (!file) {
        return HttpResponse()
            .setStatus(HttpResponse::Status::INTERNAL_ERROR)
            .setBody("{\"error\":\"Internal Error\"}", "application/json");
    }
    // 用迭代器一次性读取整个文件内容
    std::string content((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());

    std::string ext;
    auto dot = path.rfind('.');
    if (dot != std::string::npos) ext = path.substr(dot);

    // 注意：扩展名必须从 filepath 取（path="/" 映射到 index.html，没有扩展名）
    std::string mime = "text/plain; charset=utf-8";
    auto file_dot = filepath.rfind('.');
    std::string file_ext;
    if (file_dot != std::string::npos) file_ext = filepath.substr(file_dot);
    if (file_ext == ".html" || file_ext == ".htm") mime = "text/html; charset=utf-8";
    else if (file_ext == ".css")              mime = "text/css; charset=utf-8";
    else if (file_ext == ".js")               mime = "application/javascript; charset=utf-8";
    else if (file_ext == ".png")              mime = "image/png";
    else if (file_ext == ".jpg" || file_ext == ".jpeg") mime = "image/jpeg";
    else if (file_ext == ".json")             mime = "application/json; charset=utf-8";
    else if (file_ext == ".svg")              mime = "image/svg+xml";

    return HttpResponse()
        .setStatus(HttpResponse::Status::OK)
        .setBody(content, mime);
}

// broadcastWs: 向所有 WS 客户端广播消息
// ★ 加锁：ROS 广播线程在此遍历 ws_sessions_，而 EventLoop 线程可能在 onWsClose
//   中同时 erase——无锁并发修改同一 vector 会导致迭代器失效/段错误。
void HttpServer::broadcastWs(const std::string& message)
{
    std::vector<WebSocketSession*> pending_delete;
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        for (auto* ws : ws_sessions_) {
            ws->sendText(message);
        }
        // 取出待释放会话，锁外统一 delete（避免持锁 delete 阻塞 EventLoop 线程）
        pending_delete.swap(ws_delete_later_);
    }
    for (auto* ws : pending_delete) delete ws;
}

// onWsMessage/onWsClose: WebSocket 会话管理
void HttpServer::onWsMessage(WebSocketSession* session,
                              const uint8_t* data, size_t len, bool binary)
{
    // 默认忽略 WS 传入消息——由具体路由处理器处理
    (void)session; (void)data; (void)len; (void)binary;
}

void HttpServer::onWsClose(WebSocketSession* session)
{
    // 从管理列表中移除并延迟删除（remove-erase 惯用法）
    // ★ 不能在此立即 delete session：
    //   1. 调用栈上 WebSocketSession::feedData 仍在执行（Close 帧处理），
    //      delete 后访问 this 是 UAF（见 WebSocketSession.cpp Close 帧分支）；
    //   2. ws_sessions_ 可能正被广播线程 broadcastWs() 遍历，回调中 erase
    //      会使其迭代器失效。
    //   统一移入 ws_delete_later_，由 broadcastWs 在锁外安全释放。
    std::lock_guard<std::mutex> lock(ws_mutex_);
    auto& vec = ws_sessions_;
    vec.erase(std::remove(vec.begin(), vec.end(), session), vec.end());
    ws_delete_later_.push_back(session);
}

// TCP 连接关闭时调用：清理与该连接关联的 WebSocket 会话。
// ★ 浏览器直接断 TCP（FIN/RST、无 WS Close 帧）时走的是 TcpConnection 的 close
//   回调，onWsClose 不会触发，会话会一直留在 ws_sessions_（泄漏且继续被广播）。
void HttpServer::onConnClosed(TcpConnection* conn)
{
    std::lock_guard<std::mutex> lock(ws_mutex_);
    for (auto it = ws_sessions_.begin(); it != ws_sessions_.end();) {
        if ((*it)->connection() == conn) {
            ws_delete_later_.push_back(*it);
            it = ws_sessions_.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace fleetops::net
