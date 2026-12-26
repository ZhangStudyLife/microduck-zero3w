# MicroDuck Bridge V1 · Zero 3W

一条串口负责姿态、舵机和固件升级。`microduck-imu` 是唯一打开 UART5 的进程。控制程序链接 `microduck::bridge`，无需 root、Python 或自行拼串口帧。连接、查询版本、读取 IMU 均不使能电机。

[嘉立创 EDA 源文件](https://github.com/ZhangStudyLife/Microduck_bridge_V1/tree/jlc-production-20261221) · [GCC 固件](https://github.com/ZhangStudyLife/Microduck_bridge_mcucode) · [MDB1 线格式](https://github.com/ZhangStudyLife/Microduck_bridge_mcucode/blob/main/docs/串口协议.md) · [C++ 头文件](include/microduck/bridge.hpp)

## 接线与安装

断电接线，使用 3.3 V 串口。J1 的 1 脚 GND 接瑞莎 34 脚，3 脚 TX 接 33 脚 RX，4 脚 RX 接 32 脚 TX，2 脚悬空。电源按板上正负标记接 9–12.6 V。BSP 使用 `rk3568-uart5-m1` 和 [设备别名](../../bsp/zero3w/udev/72-microduck-bridge.rules)，对应 `/dev/ttyS5`。系统升级会保留已手动禁用的 overlay。

使用本分支同一构建的 `microduck-bsp-zero3w`、`libmicroduck0`、`microduck-imu`、`microduck-tools`，网页与运控分别为 `microduck-view`、`microduck-control`。需要编译自己的程序时加装 `libmicroduck-dev`。新装 BSP 后重启，运行账号加入 `microduck` 组。控制服务保持默认禁用，只有操作员主动连接才启动舵机扫描。

```sh
bridgectl version
bridgectl status
bridgectl sample
bridgectl rate 100
bridgectl calibration
```

| 需求 | C++ 方法 | 说明 |
|---|---|---|
| 版本和连接 | `version()`、`baud(3000000)` | 自动探测八档，显示版本、提交、代次和活动槽。升级及重启后恢复默认 3 Mbps。 |
| 获取姿态 | `sample()` 或 `Stream::read()` | 主动查询获得板端样本年龄。订阅按 50 / 100 Hz 接收，板端解算约 1 kHz。 |
| 读取关节 | `begin(10)`、`drive(nullptr, 0)` | 显式上电，等待约 3.4 秒寻址。空目标组发送零力矩，`motors()` 只读缓存。 |
| 发一组目标 | `drive(targets, count, true)` | 返回本组序号、关节响应和最新 IMU。每次提交整个目标集。 |
| 关闭电源 | `stop()` | 三路共用开关。也可执行 `bridgectl stop`。 |
| 维护 | `status()`、`control()`、`upgrade()` | 状态含 MCU、总线和主机计数，比较一轮前后的差值。 |

## 自己写应用

```cmake
find_package(MicroDuck CONFIG REQUIRED)
add_executable(read_imu read_imu.cpp)
target_link_libraries(read_imu PRIVATE microduck::bridge)
```

```cpp
#include <microduck/bridge.hpp>
#include <iostream>

int main() {
    microduck::bridge::Client bridge;
    auto id = bridge.version();
    auto s = bridge.sample();
    if (!id.confirmed || !s.valid()) return 1;
    std::cout << s.sample << "  " << s.gyro_rad_s[2] << " rad/s\n";
}
```

持续接收 IMU 时，直接使用订阅流。100 Hz 模式下每 10 ms 一帧。消费端应持续读出，检查序号、有效位与年龄。超过应用时限要丢掉旧样本。以下片段用 20 ms 作为示例。

```cpp
using namespace std::chrono_literals;
microduck::bridge::Stream stream;
microduck::bridge::Observation frame;
if (stream.read(frame, 30ms) && frame.imu.valid() && frame.delivery_us < 20000) {
    // frame.imu.gravity 和 frame.imu.gyro_rad_s 都在传感器坐标系中
}
```

每个调用线程单独创建一个长连接，避免每轮启动进程。SDK 调用失败抛出异常。驱动连接中断时丢弃旧目标，在新连接重新读取位置，由操作员决定是否再次使能。

- **姿态** 四元数顺序为 wxyz。角速度为 rad/s，加速度为 g。`gravity` 是传感器坐标下的单位重力向量。已知安装旋转时用 `body(s, sensor_to_body)` 转成机身角速度和投影重力。也可用两次静止的重力方向 `mounting(level, nose_up)` 求安装旋转。策略只做一次坐标转换，校准中、失效或过期的观测不可直接送入网络。
- **关节** 由 `Axis{bus, id}` 寻址。bus 取 1–3，ID 取 0–14，合计最多 15 轴。`q` 为转子多圈位置除以减速比后的 rad，`velocity` 为 rad/s，力矩为 N·m。`output_deg` 是独立的单圈编码器。实时组只使用 `fresh()`、`healthy()` 通过的位置和速度，温度和力矩另用诊断页 `motors()`。
- **时序** `begin(0)` 显式建立连续会话，固定时长可选 1–180 秒。建议每 10 ms 发一组。未列出的节点回零力矩。旧目标约 30 ms 后失效，连续模式约 500 ms 没有新组就停供电。应用意外退出时服务立即请求停机。丢回执只补读，禁止重发旧动作。
- **延迟** `Client::timing()` 给出本次调用的派发、服务和返回耗时。`Group::roundtrip_us` 为服务写 UART 到收到回执的时间。`sent_us - accepted_us` 是 MCU 收到命令至首个目标发出的时间，按 uint32 回卷。订阅的 `delivery_us` 仅从服务收帧计到应用读取。机械响应要看后续编码器变化。

## 实时性与功耗

Zero 3W 的 BSP 在连续读取 IMU 或收发舵机组时临时提高整板的 CPU 最低频率至 1.104 GHz，并申请 49 µs 的 CPU 唤醒延迟上限。最高频率和内核温控保持原设置。单次查版本或状态不会启用。串口服务只向本地管道写一个通知字节，频率和设备路径写在 [BSP 程序](../../bsp/zero3w/bridge_latency.cpp) 中。辅助进程退出后由内核释放延迟请求，正常退出及 systemd 停止钩子都会核对并恢复原先的最低频率。

可以在运行中执行 `systemctl status microduck-bridge-latency.service`。最后一次通知后约一秒自动退出。需要比较默认省电状态时，停止 `microduck-bridge-latency.socket`，恢复时启动同一个 socket。缺少这一组件时，串口通信和停机路径仍然可用。

## 维护与升级

保持板子静止后可用 `bridgectl calibrate gyro`。多姿态标定从 `calibrate accel` 开始，每次换姿态并静止后执行 `calibrate capture`，用 `status` 核对采集状态，最后 `calibrate solve`。确认结果有效后才执行 `save-cal`。传感器异常可单独 `recover-imu`，整板软复位用 `reboot`。

从 [GitHub Release](https://github.com/ZhangStudyLife/Microduck_bridge_mcucode/releases) 下载同版本的 ZIP 和 SHA256SUMS。首次装空板使用 SWD 烧录 `factory.hex`。已有 Boot 的设备使用以下命令。

```sh
sha256sum --check --ignore-missing SHA256SUMS
bridgectl stop
bridgectl upgrade MicroDuck-v0.5.1-gcc.ota.zip --apply
bridgectl version
```

上传完成后继续等待运行槽核验和确认复位，以目标版本和 `confirmed=true` 为准。中断后先查询版本。Boot 已在等待接收时可追加 `--recovery`。只对确认缺失 IMU 的维修板使用 `--allow-no-imu`。串口没有签名认证，只安装可信版本。

## 验证

`bridge-wire` 检查单位、坐标和帧。`bridge-service` 用伪终端模拟 15 轴和双槽升级。实机可用 [C++ 台架工具](../../tools/board/bridge_bench.cpp)，先做只读测试。

```sh
g++ -O2 -std=c++17 tools/board/bridge_bench.cpp -lmicroduck_bridge -o bridge-bench
./bridge-bench stream 10 > stream.csv
./bridge-bench imu 100 30 > imu.csv
```

`bridgectl scan --power` 会短时使能电源。运动测试仅适用于总线 1 单独连接 10、11 号且舵盘悬空的台架。正弦和阶跃均先读当前位置，再围绕该点执行 ±8°，测试退出时关闭电源。
