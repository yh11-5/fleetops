// ============================================================================
// WebSocketSession.cpp — WebSocket RFC 6455 帧编解码实现
//
// 帧格式 (RFC 6455 §5.2):
//   Byte 0: [FIN 1bit][RSV 3bit][opcode 4bit]
//   Byte 1: [MASK 1bit][payload_len 7bit]
//   Byte 2+: 扩展长度 (payload_len==126: +2字节, ==127: +8字节)
//   之后:     [Masking-key 4byte] (如果 MASK=1)
//   之后:     [Payload Data]
//
// opcode: 0x1=Text  0x2=Binary  0x8=Close  0x9=Ping  0xA=Pong
//
// 掩码规则：客户端→服务端 MASK=1（需 XOR 解掩码）；服务端→客户端 MASK=0。
// ============================================================================

#include "net/WebSocketSession.h"
#include "net/TcpConnection.h"

#include <cstring>
#include <iostream>

namespace fleetops::net {

// 接管 TcpConnection 的数据回调：TCP 数据到达后统一走 feedData 解析
WebSocketSession::WebSocketSession(TcpConnection* conn)
    : conn_(conn)
{
    conn->setMessageCallback([this](void*, const uint8_t* d, size_t len) {
        this->feedData(d, len);
    });
}

void WebSocketSession::setMessageCallback(WsMessageCallback cb)
{
    on_message_ = std::move(cb);
}

void WebSocketSession::setCloseCallback(WsCloseCallback cb)
{
    on_close_ = std::move(cb);
}

// sendText: 发送文本帧（opcode 0x1）
void WebSocketSession::sendText(const std::string& text)
{
    sendFrame(0x81, reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

// sendBinary: 发送二进制帧（opcode 0x2）
void WebSocketSession::sendBinary(const uint8_t* data, size_t len)
{
    sendFrame(0x82, data, len);
}

// sendFrame: 发送一帧（服务端→客户端，MASK=0）
// ★ 注意 opcode 必须与类型一致：文本帧为 0x1、二进制帧为 0x2。
//   此前 sendText 复用 sendBinary 的 0x82（二进制），浏览器端 JSON.parse(Blob)
//   失败，导致整个前端可视化失效——已修复。
// 载荷长度按 RFC 6455 三种编码：<126 直接存；126~65535 用 2 字节扩展；>=65536 用 8 字节
void WebSocketSession::sendFrame(uint8_t opcode, const uint8_t* data, size_t len)
{
    std::vector<uint8_t> frame;

    frame.push_back(opcode);  // FIN(1) + opcode

    if (len < 126) {
        frame.push_back(static_cast<uint8_t>(len));
    } else if (len < 65536) {
        frame.push_back(126);
        frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(len & 0xFF));
    } else {
        frame.push_back(127);
        for (int i = 7; i >= 0; --i) {
            frame.push_back(static_cast<uint8_t>((len >> (i * 8)) & 0xFF));
        }
    }

    frame.insert(frame.end(), data, data + len);
    conn_->sendData(frame.data(), frame.size());
}

// feedData: 解析 WebSocket 帧（核心方法）
// TCP 是流式协议，帧可能分多次到达；未完整的帧暂存在 frame_buffer_，循环解析出所有完整帧。
void WebSocketSession::feedData(const uint8_t* data, size_t len)
{
    frame_buffer_.insert(frame_buffer_.end(), data, data + len);

    for (;;) {
        if (frame_buffer_.size() < 2) break;

        bool fin = (frame_buffer_[0] & 0x80) != 0;   // FIN 标志
        uint8_t opcode = frame_buffer_[0] & 0x0F;    // 操作码

        bool masked = (frame_buffer_[1] & 0x80) != 0;  // MASK 标志
        uint64_t payload_len = frame_buffer_[1] & 0x7F;

        // 扩展长度：126→2 字节，127→8 字节（大端序）
        size_t header_size = 2;
        if (payload_len == 126) {
            if (frame_buffer_.size() < 4) break;
            payload_len = (static_cast<uint64_t>(frame_buffer_[2]) << 8) |
                           static_cast<uint64_t>(frame_buffer_[3]);
            header_size = 4;
        } else if (payload_len == 127) {
            if (frame_buffer_.size() < 10) break;
            payload_len = 0;
            for (int i = 0; i < 8; ++i) {
                payload_len = (payload_len << 8) | frame_buffer_[2 + i];
            }
            header_size = 10;
        }

        // 完整帧 = 帧头 + 掩码密钥 + 载荷
        size_t mask_size = masked ? 4 : 0;
        size_t total = header_size + mask_size + static_cast<size_t>(payload_len);
        if (frame_buffer_.size() < total) break;

        // 提取掩码密钥并 XOR 解掩码（RFC 6455 §5.3）
        uint8_t mask_key[4] = {0};
        if (masked) {
            std::memcpy(mask_key, frame_buffer_.data() + header_size, 4);
        }

        std::vector<uint8_t> payload(payload_len);
        const uint8_t* src = frame_buffer_.data() + header_size + mask_size;
        if (masked) {
            for (size_t i = 0; i < payload_len; ++i) {
                payload[i] = src[i] ^ mask_key[i % 4];
            }
        } else {
            std::memcpy(payload.data(), src, payload_len);
        }

        frame_buffer_.erase(frame_buffer_.begin(),
                            frame_buffer_.begin() + total);

        // 控制帧：Close / Ping→Pong / Pong 忽略
        if (opcode == 0x8) {
            // ★ 先保存 conn_ 再触发 on_close_：onWsClose 会从列表移除并（延迟）删除
            //   session，若在 on_close_ 之后访问 this->conn_ 则是对已释放对象的 UAF。
            TcpConnection* conn = conn_;
            if (on_close_) on_close_(this);
            conn->close();
            return;
        } else if (opcode == 0x9) {
            // RFC 6455：收到 Ping 必须回复 Pong，载荷原样 echo
            std::vector<uint8_t> pong;
            pong.push_back(0x8A);  // FIN + opcode 0xA (Pong)
            pong.push_back(static_cast<uint8_t>(payload_len));
            pong.insert(pong.end(), payload.begin(), payload.end());
            conn_->sendData(pong.data(), pong.size());
            continue;
        } else if (opcode == 0xA) {
            continue;
        }

        // 数据帧（Text/Binary）→ 消息回调
        if (on_message_ && (opcode == 0x1 || opcode == 0x2)) {
            on_message_(this, payload.data(), payload.size(), opcode == 0x2);
        }
    }
}

// close: 发送 Close 帧并关闭底层 TCP 连接
void WebSocketSession::close()
{
    uint8_t close_frame[] = {0x88, 0x00};
    conn_->sendData(close_frame, 2);
    conn_->close();
}

} // namespace fleetops::net
