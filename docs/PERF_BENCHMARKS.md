# FleetOps 性能实测日志

实测环境：Linux (WSL2-like)，Intel CPU，`--demo` 模式（无硬件），本机回环。单位：毫秒/秒。

## 1. HTTP 并发负载（GET /api/status）

| 指标 | 2026-08-05 实测 1 | 2026-08-05 实测 2 |
|---|---|---|
| 并发连接数 | 1000 | 1000 |
| 成功响应 | 1000/1000 | 1000/1000 |
| 错误 | 0 | 0 |
| 总耗时 | 3.36s | 3.17s |
| P50 延迟 | 7.57ms | 6.47ms |
| P99 延迟 | 35.89ms | 24.48ms |
| 最大延迟 | 65.50ms | 31.37ms |

复现：`python3 scripts/bench_http.py 1000`（1000 并发 GET /api/status）。

## 2. WebSocket 长连接容量（持续接收状态推送）

| 指标 | 实测 1 | 实测 2 |
|---|---|---|
| 并发连接数 | 2000 | 2000 |
| 保持活跃 | 2000/2000 | 2000/2000 |
| 握手失败 | 0 | 0 |
| 10s 窗口总推送 | 161054 条 | 160822 条 |
| 平均每连接 | 80.5 条 (~8.1/s) | 80.4 条 (~8.0/s) |

> 推送频率 ≈8 条/秒而非 10Hz：demo 机器人状态含变化检测去重（`FleetOpsNode` 的
> `last_broadcast_` 缓存，JSON 无变化时跳过广播）。运动剧烈时逼近 10Hz。

复现：`python3 scripts/bench_ws.py 2000`（2000 并发 WS 连接保持 10s）。

> 两个脚本（`scripts/bench_http.py` / `scripts/bench_ws.py`）可随时复现本表数据。

## 3. 压测期间修复的缺陷（2026-08-05）

压测暴露并修复两个导致高并发崩溃的 bug：

1. **WebSocket 握手 Sec-WebSocket-Accept 计算越界**（`src/net/HttpContext.cpp`）
   - 原 `for (i = 0; i < 20; i += 3)` 在 `i=18` 时越界读 `hash[20]`（SHA-1 只有 20 字节），
     且未按 RFC 6455 补 `=` 填充 → 所有严格校验的 WS 客户端握手失败。
   - 修复：前 18 字节按 3 字节分组，剩余 2 字节单独编码并补 1 个 `=`。
   - 验证：`openssl` 交叉校验 accept 值一致。

2. **高并发下的 use-after-free + 无锁跨线程容器访问**（`src/net/WebSocketSession.cpp`、
   `src/net/HttpServer.cpp`）
   - 收到 Close 帧时 `onWsClose` 内 `delete session`，随后 `feedData` 仍访问
     `this->conn_` → UAF 段错误；
   - `ws_sessions_` 被 ROS 广播线程 `broadcastWs()` 与 EventLoop 线程 `onWsClose()`
     无锁并发修改 → 迭代器失效。
   - 修复：Close 帧路径先保存 `conn_` 再触发回调；`ws_sessions_` 加 `std::mutex`
     互斥，`onWsClose` 延迟删除（移入 `ws_delete_later_`，由 `broadcastWs` 锁外释放）。
   - 验证：修复后 2000 并发 WS 连续两轮全部保持活跃、服务器不再崩溃。

修复前：100 并发 WS 即出现握手失败，2000 并发时段错误崩溃（`gdb` backtrace 确认
`TcpConnection::close()` 处 SIGSEGV）。

## 4. 单元测试

`./build_test/test_fleetops`：13/13 GTest 全部通过（HTTP 解析器 / URI / 响应构建 /
WebSocket 握手）。
