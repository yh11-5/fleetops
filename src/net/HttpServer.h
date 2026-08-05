// ============================================================================
// HttpServer.h — HTTP/1.1 + WebSocket 服务端
//
// 职责：
//   1. 监听端口、接受新连接（accept）
//   2. 路由分发（GET/POST/WebSocket + 静态文件）
//   3. WebSocket 会话管理
//
// 处理流程：
//   listen → accept → TcpConnection → onHttpMessage → HttpRequest.feed()
//     ├── WebSocket升级 → WebSocketSession → 持续通信
//     └── 普通HTTP请求 → handleRequest → 返回响应
// ============================================================================
#pragma once

#include "net/EventLoop.h"
#include "net/TcpConnection.h"
#include "net/HttpContext.h"        // HttpRequest + HttpResponse
#include "net/WebSocketSession.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace fleetops::net {

// HTTP 请求处理器：接收 HttpRequest，返回 HttpResponse
using HttpHandler = std::function<HttpResponse(const HttpRequest&)>;

// WebSocket 升级处理器：当客户端请求 WS 升级时回调
using WsUpgradeHandler = std::function<void(WebSocketSession*)>;

class HttpServer {
public:
    explicit HttpServer(EventLoop* loop, uint16_t port = 8080);
    ~HttpServer();

    void get(const std::string& path, HttpHandler handler);   // 注册 GET 路由
    void post(const std::string& path, HttpHandler handler);  // 注册 POST 路由
    void ws(const std::string& path, WsUpgradeHandler handler); // 注册 WS 路径

    // 设置静态文件根目录（如 ./www）
    void setStaticDir(const std::string& dir) { static_dir_ = dir; }

    void start();              // 开始监听（绑定端口 + accept）
    uint16_t port() const;     // 获取端口号

    void broadcastWs(const std::string& message);  // 向所有 WS 客户端推送

private:
    // 内部回调
    void onAccept();                      // 接受新连接
    void onHttpMessage(TcpConnection* conn, const uint8_t* data, size_t len);
    void onWsMessage(WebSocketSession* session, const uint8_t* data,
                     size_t len, bool binary);
    void onWsClose(WebSocketSession* session);
    void onConnClosed(TcpConnection* conn);  // TCP 连接关闭：清理关联 WS 会话 + 释放连接

    HttpResponse serveStatic(const std::string& path);  // 静态文件服务
    HttpResponse handleRequest(const HttpRequest& req);  // 路由分发

    EventLoop*  loop_;           // 所属 EventLoop
    int         listen_fd_{-1};  // 监听 socket fd
    uint16_t    port_;           // 监听端口
    std::string static_dir_{"./www"};  // 静态文件根目录

    // 路由表
    std::map<std::string, HttpHandler>   get_handlers_;
    std::map<std::string, HttpHandler>   post_handlers_;
    std::map<std::string, WsUpgradeHandler> ws_handlers_;

    // 活跃连接列表
    std::vector<TcpConnection*>       connections_;    // TCP 连接
    std::vector<WebSocketSession*>    ws_sessions_;    // WebSocket 会话

    // ws_sessions_ 跨线程访问保护：ROS 广播线程 broadcastWs() 与
    // EventLoop 线程 onWsClose() 并发读写，必须互斥。
    std::mutex                        ws_mutex_;
    // 已从活跃列表移除、待释放的会话（延迟删除，见 onWsClose）
    std::vector<WebSocketSession*>    ws_delete_later_;
};

} // namespace fleetops::net
