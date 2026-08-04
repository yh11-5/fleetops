// ============================================================================
// HttpContext.h — HTTP 请求解析器 + 响应构建器
//
// 包含两个类：
//   1. HttpRequest  — HTTP/1.1 请求的状态机解析器
//   2. HttpResponse — HTTP 响应构建器（含 WebSocket 握手）
//
// 状态机设计：
//   REQUEST_LINE → HEADERS → BODY → DONE
//                      ↑ 遇到空行时判断
//                      └── Content-Length > 0 → 进入 BODY
//                      └── Content-Length = 0 → 直接 DONE
//
// WebSocket 握手（RFC 6455 §4.2.2）：
//   Server 收到 GET 请求，检查 Upgrade: websocket
//   从 Sec-WebSocket-Key 计算 accept：
//     accept = Base64(SHA1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
//   返回 101 Switching Protocols
// ============================================================================
#pragma once

#include <cstdint>       // uint8_t
#include <map>           // std::map
#include <string>
#include <vector>

namespace fleetops::net {

// HttpRequest — HTTP/1.1 请求解析器
class HttpRequest {
public:
    // HTTP 方法枚举
    enum class Method { GET, POST, UNKNOWN };
    // ★ 状态机状态（4 个状态的流转条件）
    enum class State { REQUEST_LINE, HEADERS, BODY, DONE, ERROR };

    void reset();  // 重置解析器（支持连接复用）

    // ★ 核心方法：向解析器喂数据，返回 true 表示收到完整请求
    bool feed(const uint8_t* data, size_t len);

    Method      method() const;
    std::string methodString() const;
    std::string uri() const { return uri_; }
    std::string path() const;   // 从 URI 中提取路径（去掉查询参数）
    std::string query() const;  // 从 URI 中提取查询参数
    std::string header(const std::string& key) const;  // 按名称取头部
    std::string body() const;
    std::string version() const;
    bool        keepAlive() const;
    bool        isWebSocketUpgrade() const;  // 是否是 WebSocket 升级请求

    State state() const;

    // WebSocket 握手中的 Sec-WebSocket-Key
    std::string webSocketKey() const;

private:
    // 内部解析函数
    bool parseRequestLine(const std::string& line);  // 解析 "GET /path HTTP/1.1"
    bool parseHeaderLine(const std::string& line);   // 解析 "Key: Value"

    State state_{State::REQUEST_LINE};                         // 当前解析状态
    Method method_{Method::UNKNOWN};                           // HTTP 方法
    std::string uri_;                                          // 原始 URI（含 ?query）
    std::string version_;                                      // HTTP 版本
    std::map<std::string, std::string> headers_;               // 头部键值对
    std::string body_;                                         // 请求体

    std::string raw_buffer_;  // 未解析的原始数据缓冲区（TCP 分包时暂存）
    size_t      content_length_{0};  // Content-Length 头部值

    static constexpr size_t MAX_BODY_SIZE = 1048576;  // 最大请求体：1MB
};

// HttpResponse — HTTP 响应构建器
class HttpResponse {
public:
    // 常用 HTTP 状态码
    enum class Status {
        OK = 200,
        BAD_REQUEST = 400,
        NOT_FOUND = 404,
        UPGRADE_REQUIRED = 426,
        INTERNAL_ERROR = 500,
    };

    // 构建器模式（返回自身引用，支持链式调用）
    HttpResponse& setStatus(Status s);
    HttpResponse& setHeader(const std::string& key, const std::string& value);
    HttpResponse& setBody(const std::string& body, const std::string& content_type = "text/plain");
    HttpResponse& setBody(const uint8_t* data, size_t len, const std::string& content_type);

    /// 构建完整的 HTTP 响应字符串
    std::string build() const;

    /// 构建 WebSocket 101 升级响应
    /// 输入：客户端发来的 Sec-WebSocket-Key
    /// 输出：含 Sec-WebSocket-Accept 的 101 响应
    std::string buildWebSocketUpgrade(const std::string& key);

private:
    Status  status_{Status::OK};                         // HTTP 状态码
    std::map<std::string, std::string> headers_;          // 响应头部
    std::string body_;                                     // 响应体
    std::string content_type_{"text/plain"};               // 默认内容类型
    static std::string statusString(Status s);             // 状态码→文本
};

} // namespace fleetops::net
