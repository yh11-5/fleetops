// ============================================================================
// EventLoop.cpp — epoll 事件循环实现
//
// 核心方法 loop() 的流程：
//   1. 计算最近定时器的剩余时间作为 epoll_wait 的 timeout
//   2. epoll_wait 等待事件就绪
//   3. 如果是因为 timeout 返回（nfds==0）→ 处理定时器
//   4. 如果有 fd 就绪 → 遍历事件并调用对应的回调
//   5. 回到步骤 1
//
// ============================================================================

#include "net/EventLoop.h"

#include <sys/epoll.h>      // epoll_create1, epoll_ctl, epoll_wait
#include <unistd.h>          // close
#include <cstring>           // strerror
#include <iostream>          // cerr

namespace fleetops::net {

// epoll_create1(EPOLL_CLOEXEC): 创建 epoll 实例
// EPOLL_CLOEXEC: 执行 exec 时自动关闭该 fd，防止泄漏到子进程
EventLoop::EventLoop()
{
    epoll_fd_ = epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd_ < 0) {
        throw std::runtime_error("epoll_create1 failed");
    }

    // eventfd 用于跨线程唤醒 epoll_wait：stop() 写入一个计数，
    // 让阻塞在 epoll_wait 的 loop 线程立即返回并检测到 quit_。
    wake_fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd_ < 0) {
        throw std::runtime_error("eventfd failed");
    }
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = wake_fd_;
    epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, wake_fd_, &ev);
}

// 关闭 epoll fd 并清理所有注册的回调和 fd
EventLoop::~EventLoop()
{
    if (wake_fd_ >= 0) ::close(wake_fd_);
    ::close(epoll_fd_);
    for (auto& [fd, _] : read_handlers_) {
        ::close(fd);
    }
    read_handlers_.clear();
    write_handlers_.clear();
}

void EventLoop::addReadFd(int fd, EventCallback cb)
{
    {
        std::lock_guard<std::mutex> lock(handlers_mtx_);
        read_handlers_[fd] = std::move(cb);
    }

    // EPOLLET 边缘触发：只通知一次，必须把数据读完
    epoll_event ev;
    ev.events = EPOLLIN | EPOLLET;
    ev.data.fd = fd;
    if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev) < 0) {
        std::cerr << "[EventLoop] epoll_ctl ADD failed: "
                  << std::strerror(errno) << "\n";
    }
}

void EventLoop::addWriteFd(int fd, EventCallback cb)
{
    {
        std::lock_guard<std::mutex> lock(handlers_mtx_);
        write_handlers_[fd] = std::move(cb);
    }

    epoll_event ev;
    ev.events = EPOLLOUT | EPOLLET;
    ev.data.fd = fd;
    // ★ 先用 MOD（可能 fd 已被注册读事件）
    // 如果 MOD 失败（未注册），再用 ADD
    if (epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &ev) < 0) {
        epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev);
    }
}

void EventLoop::updateEvents(int fd, uint32_t events)
{
    epoll_event ev;
    ev.events = events | EPOLLET;  // 始终保持 ET 模式
    ev.data.fd = fd;
    epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &ev);
}

void EventLoop::removeFd(int fd)
{
    {
        std::lock_guard<std::mutex> lock(handlers_mtx_);
        read_handlers_.erase(fd);
        write_handlers_.erase(fd);
    }
    epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
}

int EventLoop::addTimer(int interval_ms, TimerCallback cb)
{
    int id = next_timer_id_++;
    timers_[id] = {interval_ms, std::move(cb), interval_ms};
    return id;
}

void EventLoop::removeTimer(int timer_id)
{
    timers_.erase(timer_id);
}

// loop: epoll 事件循环（核心），阻塞运行直到 stop()
void EventLoop::loop()
{
    int timeout_ms = -1;  // -1 表示无限等待

    while (!quit_) {
        // 找到最近要触发的定时器，用它的剩余时间作为 timeout
        timeout_ms = -1;
        if (!timers_.empty()) {
            timeout_ms = timers_.begin()->second.remaining_ms;
            for (auto& [_, t] : timers_) {
                if (t.remaining_ms < timeout_ms)
                    timeout_ms = t.remaining_ms;
            }
        }

        int nfds = epoll_wait(epoll_fd_, events_.data(), kMaxEvents,
                              timeout_ms);
        if (nfds < 0) {
            if (errno == EINTR) continue;  // 被信号中断，重试
            break;                          // 其他错误，退出
        }

        // nfds == 0：epoll_wait 因 timeout 返回，需要检查定时器
        if (nfds == 0 && !timers_.empty()) {
            for (auto it = timers_.begin(); it != timers_.end();) {
                it->second.remaining_ms -= timeout_ms;
                if (it->second.remaining_ms <= 0) {
                    it->second.cb();                     // 触发回调
                    it->second.remaining_ms = it->second.interval_ms; // 重置
                }
                ++it;
            }
            continue;
        }

        for (int i = 0; i < nfds; ++i) {
            int fd = events_[i].data.fd;

            // wake_fd：跨线程唤醒信号（stop() 写入），读走计数并检查退出
            if (fd == wake_fd_) {
                uint64_t val;
                ssize_t r = ::read(wake_fd_, &val, sizeof(val));
                (void)r;
                if (quit_.load()) break;
                continue;
            }

            // EPOLLHUP/EPOLLERR 与 EPOLLIN 一起处理：连接关闭时可能只触发
            // HUP 而不触发 IN，不处理会导致 fd 泄漏
            if (events_[i].events & (EPOLLIN | EPOLLHUP | EPOLLERR)) {
                EventCallback cb;
                bool has = false;
                {
                    // 锁内拷贝回调、锁外执行：回调里可能再次调用 removeFd（如 close）
                    std::lock_guard<std::mutex> lock(handlers_mtx_);
                    auto it = read_handlers_.find(fd);
                    if (it != read_handlers_.end()) { cb = it->second; has = true; }
                }
                if (has) cb();  // 调用读回调（TcpConnection::handleRead）
            }

            if (events_[i].events & EPOLLOUT) {
                EventCallback cb;
                bool has = false;
                {
                    std::lock_guard<std::mutex> lock(handlers_mtx_);
                    auto it = write_handlers_.find(fd);
                    if (it != write_handlers_.end()) { cb = it->second; has = true; }
                }
                if (has) cb();  // 调用写回调（TcpConnection::handleWrite）
            }
        }
    }
}

// stop: 设置 quit_ = true 并通过 eventfd 唤醒阻塞在 epoll_wait 的 loop 线程。
// 此前只设 quit_ 标志，空闲（无客户端、无定时器）时 epoll_wait(-1) 永久阻塞，
// 进程无法退出——已用 eventfd 修复。
void EventLoop::stop()
{
    quit_ = true;
    if (wake_fd_ >= 0) {
        uint64_t one = 1;
        ssize_t r = ::write(wake_fd_, &one, sizeof(one));
        (void)r;
    }
}

bool EventLoop::running() const
{
    return !quit_.load();
}

} // namespace fleetops::net
