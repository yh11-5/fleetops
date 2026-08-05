// ============================================================================
// WebSocketSession.h — WebSocket 会话封装 (RFC 6455)
//
// 职责：
//   1. 在 TcpConnection 之上实现 WebSocket 帧编码/解码
//   2. 发送 Text/Binary 帧
//   3. 解析接收到的帧（含分包处理）
//   4. 处理 Ping/Pong/Close 控制帧
//
// 掩码规则：RFC 6455 要求客户端→服务端帧必须掩码（防缓存污染攻击）；
// 服务端→客户端帧不需要掩码。
// ============================================================================
#pragma once

#include <cstdint>       // uint8_t
#include <functional>    // std::function
#include <string>
#include <vector>

namespace fleetops::net {

class TcpConnection;

// WebSocket 消息回调：参数(会话指针, 数据指针, 数据长度, 是否二进制)
using WsMessageCallback = std::function<void(void* session,
                                             const uint8_t* data,
                                             size_t len, bool binary)>;

// WebSocket 关闭回调
using WsCloseCallback = std::function<void(void* session)>;

class WebSocketSession {
public:
    WebSocketSession(TcpConnection* conn);
    ~WebSocketSession() = default;

    void setMessageCallback(WsMessageCallback cb);
    void setCloseCallback(WsCloseCallback cb);

    void sendText(const std::string& text);      // 发送文本帧
    void sendBinary(const uint8_t* data, size_t len);  // 发送二进制帧

    void feedData(const uint8_t* data, size_t len);  // ★ 喂 TCP 数据（帧解析）
    void close();                                      // 发送关闭帧

    void setContext(void* ctx) { context_ = ctx; }     // 附加用户上下文
    void* context() const { return context_; }

    TcpConnection* connection() const { return conn_; }  // 底层连接（供 HttpServer 清理用）

private:
    void sendFrame(uint8_t opcode, const uint8_t* data, size_t len);  // 发送一帧（opcode 指定类型）

    TcpConnection* conn_;         // 底层 TCP 连接
    void*          context_{nullptr};  // 用户上下文指针

    // 帧解析状态（WebSocket 帧可能跨越多个 TCP 包）
    std::vector<uint8_t> frame_buffer_;  // 暂未解析的帧数据
    bool                 frame_incomplete_{false};

    WsMessageCallback on_message_;  // 数据帧到达回调
    WsCloseCallback   on_close_;    // 连接关闭回调
};

} // namespace fleetops::net
