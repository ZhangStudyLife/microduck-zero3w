#pragma once
#include <chrono>
#include <cstdint>

// 五个控制参数均使用宇树手册规定的转子端物理单位。
struct S288Command {
    unsigned mode{}; // 0：锁定；1：FOC 闭环，五个参数共同生效。
    double torque{}, speed{}, position{}, kp{}, kd{}; // 单位依次为 N·m、rad/s、rad、N·m/rad、N·m·s/rad。
};

struct S288State {
    unsigned id{}, mode{}, timeout{}, winding_temp{}, warning{};
    int case_temp{}; // 壳体和绕组温度的单位均为摄氏度。
    double voltage{}, rotor_torque{}, rotor_speed{}, rotor_position{}; // 单位依次为 V、N·m、rad/s、rad。
    double output_degrees{}; // 独立输出编码器的单圈角度，范围 [0, 360) 度。
    uint32_t error{}; // 设备错误码只上报，驱动不据此执行动作。
};

// 一条串口总线对应一个对象，由调用者保证依次收发。
class S288Bus {
public:
    S288Bus() = default;
    ~S288Bus() { close(); } // 仅关闭文件描述符，不发送电机命令。
    S288Bus(const S288Bus&) = delete;
    S288Bus& operator=(const S288Bus&) = delete;
    bool open(const char* rx_device = "/dev/ttyS4", const char* tx_spi = "/dev/spidev1.0"); // 固定 6 Mbps、8N1；失败返回 false，原因见 errno。
    void close();
    static bool valid_command(unsigned id, const S288Command& command);
    // 电机超时保护位、主机收发总等待时间必须显式传入，没有默认值。
    // timeout_protection=false 同时按协议请求清除电机超时标志。
    // 仅支持 ID 0～14，不广播；失败时 state 不变，原因见 errno。
    // 主机等待到期仅返回失败，不发送停机、不改目标、不重连。
    bool exchange(unsigned id, const S288Command& command, bool timeout_protection,
                  S288State& state, std::chrono::microseconds wait);
    bool exchange(unsigned id, const S288Command& command, bool timeout_protection,
                  S288State& state, std::chrono::microseconds wait, bool& transmitted);
private:
    int rx_fd_ = -1, tx_fd_ = -1;
};
