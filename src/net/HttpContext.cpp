// ============================================================================
// HttpContext.cpp — HTTP/1.1 解析器 + 响应构建器实现
//
// ★ 本文件的两个核心设计点：
//   1. HTTP 状态机解析（feed() 方法）
//   2. WebSocket 握手中的 SHA-1 + Base64 计算（buildWebSocketUpgrade）
//
// HTTP 解析器为什么不一条一条读？
// → TCP 是流式协议，一个 HTTP 请求可能被分成多个 TCP 包（分包）
// → feed() 设计为"喂数据"，可能一次喂不完
// → raw_buffer_ 暂存未解析的数据，等下次 feed() 继续
//
// WebSocket 握手步骤（RFC 6455 §4.2.2）：
//   1. 客户端发 GET，含 Upgrade: websocket, Sec-WebSocket-Key
//   2. 服务端计算 key + 固定 GUID 的 SHA-1 哈希
//   3. Base64 编码哈希值
//   4. 返回 101 Switching Protocols，含 Sec-WebSocket-Accept
// ============================================================================

#include "net/HttpContext.h"

#include <cstring>       // strlen
#include <sstream>       // std::ostringstream, std::istringstream
#include <iostream>
#include <openssl/sha.h> // SHA1 函数

namespace fleetops::net {

// HttpRequest — HTTP/1.1 请求解析

// reset: 重置解析器（复用连接时调用）
void HttpRequest::reset()
{
    state_ = State::REQUEST_LINE;  // 回到起点
    method_ = Method::UNKNOWN;
    uri_.clear();
    version_.clear();
    headers_.clear();
    body_.clear();
    raw_buffer_.clear();
    content_length_ = 0;
}

// feed: 状态机核心方法
// 返回 true 表示解析出了完整请求，false 表示还需要更多数据
bool HttpRequest::feed(const uint8_t* data, size_t len)
{
    raw_buffer_.append(reinterpret_cast<const char*>(data), len);

    while (state_ != State::DONE && state_ != State::ERROR) {
        // 查找 "\r\n" 分隔符——HTTP 协议每行以 \r\n 结束
        size_t pos = raw_buffer_.find("\r\n");
        if (pos == std::string::npos && state_ != State::BODY) {
            break;  // 还没收到完整的一行，等更多数据
        }

        // 状态 1：解析请求行（格式: METHOD URI HTTP/1.1，如 GET /api/status HTTP/1.1）
        if (state_ == State::REQUEST_LINE) {
            std::string line = raw_buffer_.substr(0, pos);
            raw_buffer_.erase(0, pos + 2);  // 移除已解析的部分（含 \r\n）
            if (!parseRequestLine(line)) {
                state_ = State::ERROR;
                return false;
            }
            state_ = State::HEADERS;
        }

        // 状态 2：解析头部
        else if (state_ == State::HEADERS) {
            if (pos == 0) {
                // 空行 = 头部结束
                raw_buffer_.erase(0, 2);

                auto cl = headers_.find("Content-Length");
                if (cl != headers_.end()) {
                    content_length_ = std::stoul(cl->second);
                }

                // 请求体大小限制
                if (content_length_ > MAX_BODY_SIZE) {
                    state_ = State::ERROR;
                    return false;
                }

                // 有请求体 → 进入 BODY 状态，否则完成
                if (content_length_ > 0) {
                    state_ = State::BODY;
                } else {
                    state_ = State::DONE;
                }
            } else {
                std::string line = raw_buffer_.substr(0, pos);
                raw_buffer_.erase(0, pos + 2);
                if (!parseHeaderLine(line)) {
                    state_ = State::ERROR;
                    return false;
                }
            }
        }

        // 状态 3：读取请求体
        else if (state_ == State::BODY) {
            if (raw_buffer_.size() >= content_length_) {
                body_ = raw_buffer_.substr(0, content_length_);
                state_ = State::DONE;
            } else {
                break;  // 请求体还没完整——等更多数据
            }
        }
    }

    return state_ == State::DONE;
}

// parseRequestLine: 解析 "GET /path HTTP/1.1"
bool HttpRequest::parseRequestLine(const std::string& line)
{
    std::istringstream iss(line);
    std::string meth;
    iss >> meth >> uri_ >> version_;

    if (meth == "GET")       method_ = Method::GET;
    else if (meth == "POST") method_ = Method::POST;
    else                     method_ = Method::UNKNOWN;

    return !uri_.empty();  // URI 不能为空
}

// parseHeaderLine: 解析 "Key: Value"
bool HttpRequest::parseHeaderLine(const std::string& line)
{
    auto pos = line.find(": ");  // 分隔符是 ": "（冒号+空格）
    if (pos == std::string::npos) return false;
    std::string key = line.substr(0, pos);
    std::string val = line.substr(pos + 2);
    headers_[key] = val;
    return true;
}

std::string HttpRequest::methodString() const
{
    switch (method_) {
        case Method::GET:    return "GET";
        case Method::POST:   return "POST";
        default:             return "UNKNOWN";
    }
}

// 从 "/api/status?cmd=forward" 中提取 "/api/status"
std::string HttpRequest::path() const
{
    auto pos = uri_.find('?');
    return (pos == std::string::npos) ? uri_ : uri_.substr(0, pos);
}

// 从 "/api/status?cmd=forward" 中提取 "cmd=forward"
std::string HttpRequest::query() const
{
    auto pos = uri_.find('?');
    return (pos == std::string::npos) ? "" : uri_.substr(pos + 1);
}

// 按名称取头部——大小写敏感（HTTP 规范要求不区分，这里简化了）
std::string HttpRequest::header(const std::string& key) const
{
    auto it = headers_.find(key);
    return (it != headers_.end()) ? it->second : "";
}

// 检查 Connection: keep-alive
bool HttpRequest::keepAlive() const
{
    auto it = headers_.find("Connection");
    return (it != headers_.end() && it->second == "keep-alive");
}

// 检查是否是 WebSocket 升级请求
// 要求同时存在: Upgrade: websocket 和 Connection: Upgrade
bool HttpRequest::isWebSocketUpgrade() const
{
    auto up = header("Upgrade");
    auto conn = header("Connection");
    return (up.find("websocket") != std::string::npos &&
            conn.find("Upgrade") != std::string::npos);
}

// 获取 Sec-WebSocket-Key
std::string HttpRequest::webSocketKey() const
{
    return header("Sec-WebSocket-Key");
}

HttpRequest::Method HttpRequest::method() const
{
    return method_;
}

std::string HttpRequest::body() const
{
    return body_;
}

std::string HttpRequest::version() const
{
    return version_;
}

HttpRequest::State HttpRequest::state() const
{
    return state_;
}

// HttpResponse — HTTP 响应构建

// 状态码 → 文本映射
std::string HttpResponse::statusString(Status s)
{
    switch (s) {
        case Status::OK:               return "200 OK";
        case Status::BAD_REQUEST:      return "400 Bad Request";
        case Status::NOT_FOUND:        return "404 Not Found";
        case Status::UPGRADE_REQUIRED: return "426 Upgrade Required";
        case Status::INTERNAL_ERROR:   return "500 Internal Server Error";
    }
    return "500 Internal Server Error";
}

// setStatus / setHeader / setBody：构建器方法
HttpResponse& HttpResponse::setStatus(Status s)
{
    status_ = s;
    return *this;  // 返回引用支持链式调用
}

HttpResponse& HttpResponse::setHeader(const std::string& key,
                                       const std::string& value)
{
    headers_[key] = value;
    return *this;
}

HttpResponse& HttpResponse::setBody(const std::string& body,
                                     const std::string& content_type)
{
    body_ = body;
    content_type_ = content_type;
    headers_["Content-Type"] = content_type;
    return *this;
}

HttpResponse& HttpResponse::setBody(const uint8_t* data, size_t len,
                                     const std::string& content_type)
{
    body_.assign(reinterpret_cast<const char*>(data), len);
    content_type_ = content_type;
    headers_["Content-Type"] = content_type;
    return *this;
}

// build: 构建完整 HTTP 响应字符串
// 生成格式：
//   HTTP/1.1 200 OK\r\n
//   Content-Type: application/json\r\n
//   Content-Length: 42\r\n
//   \r\n
//   {"status":"ok","data":"..."}
std::string HttpResponse::build() const
{
    std::ostringstream oss;
    oss << "HTTP/1.1 " << statusString(status_) << "\r\n";
    for (auto& [k, v] : headers_) {
        oss << k << ": " << v << "\r\n";
    }
    oss << "Content-Length: " << body_.size() << "\r\n";
    oss << "\r\n";  // 头部结束的空行
    oss << body_;   // 响应体
    return oss.str();
}

// buildWebSocketUpgrade: 构建 WebSocket 101 响应（计算 Sec-WebSocket-Accept）
//
// RFC 6455 §4.2.2:
//   accept = Base64(SHA1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
//   其中 key 是客户端发来的 Sec-WebSocket-Key
//   258EAFA5... 是固定 GUID（RFC 定义的标准魔数）
std::string HttpResponse::buildWebSocketUpgrade(const std::string& key)
{
    // key + 魔数 → SHA-1 哈希
    std::string magic = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char hash[SHA_DIGEST_LENGTH];  // SHA_DIGEST_LENGTH = 20
    SHA1(reinterpret_cast<const unsigned char*>(magic.data()),
         magic.size(), hash);

    // SHA-1 哈希 → Base64 编码
    // Base64 编码表
    static const char b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    // SHA-1 输出 20 字节 → Base64 需要 28 字符（18 字节编成 24 字符，剩余 2 字节编成 3 字符 + 1 个 '='）
    // 每 3 字节一组编码为 4 个 Base64 字符
    std::string accept;
    accept.reserve(28);
    int i = 0;
    for (; i + 2 < 20; i += 3) {
        // 3 字节拼成 24 位整数
        uint32_t val = (static_cast<uint32_t>(hash[i]) << 16) |
                       (static_cast<uint32_t>(hash[i+1]) << 8) |
                       static_cast<uint32_t>(hash[i+2]);
        // 每 6 位（24/4=6）对应一个 Base64 字符
        accept += b64[(val >> 18) & 0x3F];
        accept += b64[(val >> 12) & 0x3F];
        accept += b64[(val >> 6) & 0x3F];
        accept += b64[val & 0x3F];
    }
    // 剩余 2 字节（hash[18..19]，16 bit）→ 3 个 Base64 字符 + 1 个 '=' 填充
    uint32_t tail = (static_cast<uint32_t>(hash[i]) << 16) |
                    (static_cast<uint32_t>(hash[i+1]) << 8);
    accept += b64[(tail >> 18) & 0x3F];
    accept += b64[(tail >> 12) & 0x3F];
    accept += b64[(tail >> 6) & 0x3F];
    accept += '=';

    // 构建 101 响应
    std::ostringstream oss;
    oss << "HTTP/1.1 101 Switching Protocols\r\n"
        << "Upgrade: websocket\r\n"
        << "Connection: Upgrade\r\n"
        << "Sec-WebSocket-Accept: " << accept << "\r\n"
        << "\r\n";
    return oss.str();
}

} // namespace fleetops::net
