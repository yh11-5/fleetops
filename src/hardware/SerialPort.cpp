// ============================================================================
// SerialPort.cpp — 串口驱动实现
//
// ★ termios 配置流程（了解硬件通信协议）：
// 1. open(O_RDWR | O_NOCTTY) — O_NOCTTY 防止串口成为控制终端
// 2. tcgetattr → 修改 → tcsetattr — 标准的 termios 三段式
// 3. cfsetispeed / cfsetospeed — 设置波特率（输入/输出可不同）
// 4. c_cflag: 数据位/校验/停止位/流控
// 5. c_lflag: 清除 ICANON → 原始模式（不按行处理）
// 6. c_iflag: 清除 IXON/IXOFF → 无软件流控
// 7. c_oflag: 清除 OPOST → 原始输出
// 8. VMIN/VTIME: 控制读取行为（阻塞/超时/非阻塞）
//
// 组帧协议: [4B total_len][1B msg_id][payload]
//   读取时先读 4 字节得到总长度，再读剩余部分
// ============================================================================

#include "hardware/SerialPort.h"
#include <cstring>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

namespace fleetops { namespace hardware {

SerialPort::SerialPort(const SerialConfig& config) : config_(config) {}
SerialPort::~SerialPort() { close(); }

// 移动语义
SerialPort::SerialPort(SerialPort&& other) noexcept
    : config_(std::move(other.config_)), fd_(other.fd_)
{ other.fd_ = -1; }

SerialPort& SerialPort::operator=(SerialPort&& other) noexcept
{
    if (this != &other) { close();
        config_ = std::move(other.config_);
        fd_ = other.fd_; other.fd_ = -1; }
    return *this;
}

bool SerialPort::open()
{
    if (fd_ >= 0) return true;
    fd_ = ::open(config_.device.c_str(), O_RDWR | O_NOCTTY);
    if (fd_ < 0) return false;
    return configure();
}

void SerialPort::close()
{ if (fd_ >= 0) { ::close(fd_); fd_ = -1; } }

// termios 配置：将串口设置为原始模式（raw mode）
bool SerialPort::configure()
{
    struct termios tty{};
    if (tcgetattr(fd_, &tty) != 0) { ::close(fd_); fd_ = -1; return false; }

    speed_t baud;
    switch (config_.baud_rate) {
        case 9600:   baud = B9600;   break;  case 19200:  baud = B19200;  break;
        case 38400:  baud = B38400;  break;  case 57600:  baud = B57600;  break;
        case 115200: baud = B115200; break;  case 230400: baud = B230400; break;
        case 460800: baud = B460800; break;  case 921600: baud = B921600; break;
        default:     baud = B115200; break;
    }
    cfsetispeed(&tty, baud);  cfsetospeed(&tty, baud);

    tty.c_cflag |= (CLOCAL | CREAD);
    tty.c_cflag &= ~CSIZE;
    switch (config_.data_bits) {
        case 5: tty.c_cflag |= CS5; break;  case 6: tty.c_cflag |= CS6; break;
        case 7: tty.c_cflag |= CS7; break;  default: tty.c_cflag |= CS8; break;
    }
    switch (config_.parity) {
        case 'E': case 'e': tty.c_cflag |= PARENB; tty.c_cflag &= ~PARODD; break;
        case 'O': case 'o': tty.c_cflag |= PARENB; tty.c_cflag |= PARODD; break;
        default: tty.c_cflag &= ~PARENB; break;
    }
    if (config_.stop_bits == 2) tty.c_cflag |= CSTOPB;
    else tty.c_cflag &= ~CSTOPB;
    if (config_.hardware_flow) tty.c_cflag |= CRTSCTS;
    else tty.c_cflag &= ~CRTSCTS;

    tty.c_lflag &= ~(ICANON | ECHO | ECHOE | ECHOK | ECHONL | ISIG);
    tty.c_iflag &= ~(IXON | IXOFF | IXANY | ICRNL | INLCR | IGNCR | INPCK | ISTRIP);
    tty.c_oflag &= ~OPOST;

    if (config_.read_timeout_ms == 0) {
        tty.c_cc[VMIN] = 0;  tty.c_cc[VTIME] = 0;
    } else {
        tty.c_cc[VMIN] = 0;  tty.c_cc[VTIME] = config_.read_timeout_ms / 100;
        if (tty.c_cc[VTIME] < 1) tty.c_cc[VTIME] = 1;
    }
    if (tcsetattr(fd_, TCSANOW, &tty) != 0) { ::close(fd_); fd_ = -1; return false; }
    tcflush(fd_, TCIOFLUSH);
    return true;
}

bool SerialPort::write(const uint8_t* data, size_t len)
{ return fd_ >= 0 && ::write(fd_, data, len) == static_cast<ssize_t>(len); }

bool SerialPort::write(const std::vector<uint8_t>& data)
{ return write(data.data(), data.size()); }

size_t SerialPort::read(uint8_t* buffer, size_t max_bytes)
{
    if (fd_ < 0) return 0;
    ssize_t n = ::read(fd_, buffer, max_bytes);
    return (n > 0) ? static_cast<size_t>(n) : 0;
}

std::vector<uint8_t> SerialPort::read(size_t max_bytes)
{
    std::vector<uint8_t> buf(max_bytes);
    buf.resize(read(buf.data(), max_bytes));
    return buf;
}

bool SerialPort::readMessage(SerialMessage& msg)
{
    if (fd_ < 0) return false;
    uint8_t len_buf[4];
    size_t n = read(len_buf, 4);
    if (n < 4) return false;
    uint32_t total_len = static_cast<uint32_t>(len_buf[0])
        | (static_cast<uint32_t>(len_buf[1]) << 8)
        | (static_cast<uint32_t>(len_buf[2]) << 16)
        | (static_cast<uint32_t>(len_buf[3]) << 24);
    if (total_len < 1 || total_len > 4096) return false;
    std::vector<uint8_t> payload(total_len);
    size_t read_total = 0;
    while (read_total < total_len) {
        n = read(payload.data() + read_total, total_len - read_total);
        if (n == 0) return false;
        read_total += n;
    }
    msg.msg_id = payload[0];
    msg.payload.assign(payload.begin() + 1, payload.end());
    return true;
}

bool SerialPort::flush() { return fd_ >= 0 && tcflush(fd_, TCIOFLUSH) == 0; }

}} // namespace fleetops::hardware
