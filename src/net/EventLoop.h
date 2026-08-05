// ============================================================================
// EventLoop.h — epoll 事件循环（Reactor 模式的核心）
//
// 设计思路：
//   单线程 Reactor 实现。传统的 thread-per-connection 模型在高并发下会因为
//   大量线程的上下文切换而性能骤降；Reactor 模式通过 epoll 用一个线程同时
//   管理数千个连接——当某个 fd 可读/可写时，epoll_wait 返回并调用对应回调。
// ============================================================================
#pragma once

#include <atomic>
#include <functional>   // std::function
#include <map>          // std::map
#include <memory>
#include <mutex>
#include <vector>

#include <sys/epoll.h>      // epoll_create1, epoll_ctl, epoll_wait
#include <sys/eventfd.h>    // eventfd（stop 唤醒）

namespace fleetops::net {

// 前向声明——TcpConnection 在 src/net/TcpConnection.h 中定义
class TcpConnection;

// EventCallback: 当 fd 可读或可写时被调用的回调函数
// TimerCallback: 定时器触发时被调用的回调函数
using EventCallback = std::function<void()>;
using TimerCallback = std::function<void()>;

class EventLoop {
public:
    EventLoop();             // 构造函数：epoll_create1() 创建 epoll 实例
    ~EventLoop();            // 析构函数：close(epoll_fd_)

    // 禁止拷贝——epoll fd 是系统资源，不可复制
    EventLoop(const EventLoop&) = delete;
    EventLoop& operator=(const EventLoop&) = delete;

    void addReadFd(int fd, EventCallback cb);   // 注册读事件(EPOLLIN | EPOLLET)
    void addWriteFd(int fd, EventCallback cb);  // 注册写事件(EPOLLOUT | EPOLLET)
    void updateEvents(int fd, uint32_t events); // 修改 fd 监听的事件类型
    void removeFd(int fd);                       // 从 epoll 中移除 fd

    int addTimer(int interval_ms, TimerCallback cb);  // 添加周期性定时器，返回 timer_id
    void removeTimer(int timer_id);                    // 按 timer_id 移除定时器

    void loop();       // 阻塞运行：epoll_wait -> 分发 -> 重复，不会返回
    void stop();       // 从其他线程安全停止（设置 quit_ = true）
    bool running() const;  // 查询运行状态

private:
    // epoll_wait 一次最多返回 4096 个就绪事件——足够覆盖绝大多数场景
    static constexpr int kMaxEvents = 4096;

    int  epoll_fd_;          // epoll 实例的文件描述符（epoll_create1 的返回值）
    int  wake_fd_{-1};       // eventfd：stop() 写入以唤醒阻塞的 epoll_wait（跨线程停止）
    std::atomic<bool> quit_{false};  // 停止标志——loop() 检查此标志决定是否退出

    // ★ fd -> 回调 映射表：epoll_wait 返回 fd 后，根据事件类型查表
    //   TcpConnection::close() 可被 ROS 广播线程调用（write 失败路径），会 removeFd，
    //   与 loop() 线程的 find/遍历并发——需互斥保护。
    std::mutex handlers_mtx_;
    std::map<int, EventCallback> read_handlers_;   // 读事件回调映射表
    std::map<int, EventCallback> write_handlers_;  // 写事件回调映射表

    // epoll_wait 返回的事件数组——预分配 kMaxEvents 个，避免每次循环重新分配
    std::vector<epoll_event> events_{kMaxEvents};

    // 设计：不需要 timerfd 或额外的线程。
    // 原理：epoll_wait 的 timeout 参数设置为"最近定时器的剩余毫秒数"。
    //       超时时 loop() 遍历所有定时器，递减 remaining_ms，
    //       到 0 的执行回调并重置。
    struct TimerEntry {
        int interval_ms;      // 定时器周期（毫秒）
        TimerCallback cb;     // 触发时要执行的函数
        int remaining_ms;     // 距离下次触发还有多少毫秒
    };
    std::map<int, TimerEntry> timers_;  // timer_id -> TimerEntry
    int next_timer_id_{0};              // 自增 ID 生成器
};

} // namespace fleetops::net
