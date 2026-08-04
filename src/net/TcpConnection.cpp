// ============================================================================
// TcpConnection.cpp — 非阻塞 TCP 连接实现
//
// 核心逻辑：
//   handleRead() — ET 模式读取，循环 read() 直到 EAGAIN
//     for (;;) {
//         n = read(fd, buf, 65536);
//         if n > 0  → 调用 on_message_ 回调
//         if n == 0 → 对方关闭连接
//         if n < 0 && errno == EAGAIN → 数据读完了，退出循环
//     }
//
//   sendData() — 延迟写入策略：
//     1. 如果 write_buf_ 为空，尝试直接 write()
//     2. 如果直接写没写完（部分写入），剩余数据放入 write_buf_
//     3. 注册 EPOLLOUT 事件，等 socket 可写时 handleWrite() 继续发
//
//   handleWrite() — ET 模式写入，循环 write() 直到写完或 EAGAIN
// ============================================================================

#include "net/TcpConnection.h"
#include "net/EventLoop.h"

#include <unistd.h>   // read, write, close
#include <cerrno>      // errno, EAGAIN, EWOULDBLOCK
#include <cstring>     // strerror
#include <iostream>    // cerr

namespace fleetops::net {

// 创建时自动注册读事件——连接建立后立即开始监听数据
TcpConnection::TcpConnection(EventLoop* loop, int fd)
    : loop_(loop)
    , fd_(fd)
{
    // 预分配 64KB 读缓冲区——足够容纳一次 HTTP 请求或 WebSocket 帧
    read_buf_.resize(65536);

    // ★ 注意：lambda 捕获了 this 指针——要确保 lambda 在 TcpConnection
    //   销毁前不会被调用（EventLoop::removeFd 会注销回调）
    auto self = this;
    loop_->addReadFd(fd, [self]() { self->handleRead(); });
}

TcpConnection::~TcpConnection()
{
    close();
}

// 设置数据到达和连接关闭的回调函数
void TcpConnection::setMessageCallback(MessageCallback cb)
{
    on_message_ = std::move(cb);
}

void TcpConnection::setCloseCallback(CloseCallback cb)
{
    on_close_ = std::move(cb);
}

// sendData: 发送数据（核心实现）
// 设计思路：尽量减少数据拷贝和不必要的系统调用
// 1. 如果 write_buf_ 为空（没有待发送数据），直接尝试 write()
// 2. 如果 write() 一次性发完了，什么都不用做
// 3. 如果 write() 只发了部分（缓冲区满），剩余数据入队 + 注册写事件
// 4. 如果 write_buf_ 已有数据，新数据直接追加到尾部
void TcpConnection::sendData(const uint8_t* data, size_t len)
{
    if (closed_) return;

    if (write_buf_.empty()) {
        // 直接写入——零拷贝路径
        ssize_t n = ::write(fd_, data, len);
        if (n < 0) {
            // 非阻塞模式下，如果写缓冲区满，write() 返回 -1，errno = EAGAIN
            // 这不是错误——只是说明还写不了，需要入队等待
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                close();
                return;
            }
            n = 0;  // 完全没写进去
        }
        if (static_cast<size_t>(n) < len) {
            write_buf_.insert(write_buf_.end(), data + n, data + len);
            write_pos_ = 0;
            // 注册写事件——等 socket 可写时继续发
            auto self = this;
            loop_->addWriteFd(fd_, [self]() { self->handleWrite(); });
        }
    } else {
        write_buf_.insert(write_buf_.end(), data, data + len);
    }
}

void TcpConnection::sendData(const std::string& data)
{
    sendData(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

// close: 关闭连接（从 epoll 移除 fd + close(fd) + 回调通知）
void TcpConnection::close()
{
    if (closed_) return;
    closed_ = true;
    loop_->removeFd(fd_);
    ::close(fd_);
    if (on_close_) on_close_(this);
}

// handleRead: ET 模式循环读取数据
void TcpConnection::handleRead()
{
    if (closed_) return;

    // ★ ET 模式关键：必须循环读直到 EAGAIN
    // 如果一次 read() 没读完就返回了，下次 epoll 不会通知了（因为 ET 只通知一次）
    for (;;) {
        ssize_t n = ::read(fd_, read_buf_.data(), read_buf_.size());
        if (n > 0) {
            if (on_message_) {
                on_message_(this, read_buf_.data(), static_cast<size_t>(n));
            }
        } else if (n == 0) {
            // 对方关闭连接（EOF）
            close();
            return;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // EAGAIN：ET 模式下没有更多数据，正常退出循环
                break;
            }
            close();
            return;
        }
    }
}

// handleWrite: ET 模式循环写入剩余数据
void TcpConnection::handleWrite()
{
    if (closed_ || write_buf_.empty()) return;

    // ET 模式：循环写直到写完或 EAGAIN
    for (;;) {
        ssize_t n = ::write(fd_,
                            write_buf_.data() + write_pos_,
                            write_buf_.size() - write_pos_);
        if (n > 0) {
            write_pos_ += static_cast<size_t>(n);
            if (write_pos_ >= write_buf_.size()) {
                // 写完了——清空缓冲区，移除写事件监听
                write_buf_.clear();
                write_pos_ = 0;
                loop_->updateEvents(fd_, EPOLLIN | EPOLLET);  // 只保留读事件
                break;
            }
        } else if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;  // 暂时写不了，等下次 EPOLLOUT 通知
            }
            close();  // 真正错误
            return;
        }
    }
}

} // namespace fleetops::net
