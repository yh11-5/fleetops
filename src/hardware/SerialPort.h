// ============================================================================
// SerialPort.h — 串口通信驱动（硬件抽象层）
//
// 用 POSIX termios API 实现串口读写。
// 设计目标：连接真实机器人硬件（STM32 / Arduino / 差速底盘）
//
// 支持参数：
//   - 波特率: 9600 ~ 921600
//   - 数据位: 5/6/7/8
//   - 校验位: N(无)/E(偶)/O(奇)
//   - 停止位: 1/2
//   - 硬件流控: RTS/CTS
//   - 读取超时: 可配
//
// 组帧协议: [4B 长度][1B 类型][payload...]
// ============================================================================
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fleetops { namespace hardware {

// 串口配置结构体
struct SerialConfig {
    std::string device{"/dev/ttyUSB0"};  // 设备路径（如 /dev/ttyACM0）
    int         baud_rate{115200};        // 波特率
    int         data_bits{8};              // 数据位
    char        parity{'N'};              // 校验: 'N'=无, 'E'=偶, 'O'=奇
    int         stop_bits{1};             // 停止位
    bool        hardware_flow{false};     // RTS/CTS 硬件流控
    int         read_timeout_ms{100};     // 读取超时(ms), 0=非阻塞
};

// 解析后的串口消息
struct SerialMessage {
    uint8_t  msg_id;             // 消息类型 ID
    std::vector<uint8_t> payload;  // 载荷字节
};

class SerialPort {
public:
    explicit SerialPort(const SerialConfig& config);
    ~SerialPort();

    // RAII: 禁止拷贝，允许移动
    SerialPort(const SerialPort&) = delete;
    SerialPort& operator=(const SerialPort&) = delete;
    SerialPort(SerialPort&& other) noexcept;
    SerialPort& operator=(SerialPort&& other) noexcept;

    bool open();              // 打开并配置串口
    void close();             // 关闭串口
    bool isOpen() const noexcept;

    bool write(const uint8_t* data, size_t len);         // 写原始字节
    bool write(const std::vector<uint8_t>& data);
    size_t read(uint8_t* buffer, size_t max_bytes);      // 读原始字节
    std::vector<uint8_t> read(size_t max_bytes);
    bool readMessage(SerialMessage& msg);   // 读整帧消息
    bool flush();                            // 刷新缓冲区

    const std::string& device() const noexcept;

private:
    bool configure();            // termios 参数配置

    SerialConfig config_;
    int fd_{-1};                 // 文件描述符
};

}} // namespace fleetops::hardware
