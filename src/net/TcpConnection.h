// ============================================================================
// TcpConnection.h — 非阻塞 TCP 连接封装
//
// 核心职责：
//   1. 封装一个非阻塞 socket fd 的读写操作
//   2. 提供读缓冲区和写缓冲区（数据未写完时暂存）
//   3. ET 模式下循环读写直到 EAGAIN
//   4. 通过回调通知上层（HttpServer）"有数据到了"
//
// 设计要点：
//   - 函数名 sendData() 而非 send()，避免与 POSIX ::send() 冲突
//   - read_buf_ 固定大小 64KB，write_buf_ 动态增长
//   - context_ 指针指向上层对象（HttpContext / WebSocketSession）
//
// ============================================================================
#pragma once

#include <cstdint>       // uint8_t
#include <functional>    // std::function
#include <string>
#include <vector>

#include <sys/socket.h>  // socket 操作

namespace fleetops::net {

class EventLoop;  // 前向声明，避免循环包含

// 当连接收到数据时触发：参数是(连接指针, 数据指针, 数据长度)
using MessageCallback = std::function<void(void* conn, const uint8_t* data, size_t len)>;
// 当连接关闭时触发
using CloseCallback = std::function<void(void* conn)>;
// 当新连接建立时触发（由 HttpServer 使用）
using ConnectionCallback = std::function<void(void* conn)>;

class TcpConnection {
public:
    // 构造函数：传入所属的 EventLoop 和 socket fd
    // 自动将 fd 注册到 EventLoop 的读事件（EPOLLIN | EPOLLET）
    TcpConnection(EventLoop* loop, int fd);
    ~TcpConnection();

    // 基础属性
    int fd() const { return fd_; }

    // 设置回调——由 HttpServer 调用
    void setMessageCallback(MessageCallback cb);
    void setCloseCallback(CloseCallback cb);

    // 尝试直接写入 socket，如果写不完就把剩余部分放入 write_buf_
    // 同时注册写事件（EPOLLOUT），等 socket 可写时继续发
    void sendData(const uint8_t* data, size_t len);

    // 重载：支持 std::string 直接发送
    void sendData(const std::string& data);

    void close();        // 关闭连接：从 epoll 移除 + close(fd) + 回调通知

    // 允许上层对象（HttpContext/WebSocketSession）附加到此连接上
    // 当数据到达时，通过 context_ 找到对应的处理对象
    void setContext(void* ctx) { context_ = ctx; }
    void* context() const { return context_; }

private:
    // 这些方法被注册为 EventLoop 的回调，由 EventLoop::loop() 调用
    void handleRead();   // ★ 核心：ET 模式循环读直到 EAGAIN
    void handleWrite();  // ★ 核心：ET 模式循环写直到写完或 EAGAIN
    void handleError();  // 错误处理

    EventLoop*  loop_;              // 所属的 EventLoop
    int         fd_;                // socket 文件描述符
    void*       context_{nullptr};  // 上层对象指针（类型擦除）

    std::vector<uint8_t> read_buf_;  // 读缓冲区（固定 64KB）
    std::vector<uint8_t> write_buf_; // 写缓冲区（动态增长）
    size_t               write_pos_{0};  // 写缓冲区中已发送的位置

    MessageCallback  on_message_;   // 数据到达回调
    CloseCallback    on_close_;     // 连接关闭回调

    bool closed_{false};  // 防止重复关闭
};

} // namespace fleetops::net
