# VL53L8CX SPI ToF

`microduck-tof` 通过 SPI3-M1 CS0 读取 VL53L8CX，默认使用 SPI Mode 0（与 Mode 3 同为上升沿采样、下降沿输出，可避开 RK3566 SPI3 冷上电 `CPOL=1` 1-bit 移位问题）、3 MHz、8×8、15 Hz。4×4 支持配置到 60 Hz。随包提供的 `/etc/microduck/tof.conf` 默认在无订阅 5 秒后休眠，显式设置 `idle_sleep_ms=0` 可关闭自动休眠。SPI 范围 500 kHz–3 MHz，上限见 [ST DS14161 表 8](https://www.st.com/resource/en/datasheet/vl53l8cx.pdf#page=17)。

| HAT J3（GH1.25-8P） | 网络 | Zero 3W 40-pin / HAT 电路 |
| --- | --- | --- |
| 1 | 3V3_AUX | HAT 外设 3.3 V |
| 2 | GND | 共地 |
| 3 | TOF_MOSI | Pin 19，GPIO4_C3 |
| 4 | TOF_CLK | Pin 23，GPIO4_C2 |
| 5 | TOF_MISO | Pin 21，GPIO4_C5 |
| 6 | TOF_LPN | 47 kΩ 上拉到 3V3_AUX |
| 7 | TOF_NCS | Pin 24，GPIO4_C6，47 kΩ 上拉 |
| 8 | TOF_SPI_MODE | 47 kΩ 上拉到 3V3_AUX |

J3 提供 3.3 V 电源和主机逻辑。模块端需兼容 3.3 V 主机信号，裸 VL53L8CX 芯片的 IOVDD 是 1.8 V。INT 和 PWREN 未接。安装新版 microduck-bsp-zero3w 后重启，让 U-Boot 加载 `tof-spi3-cs0.dtbo`。板端使用 `/dev/spidev3.0` 和系统 spidev 组权限。

## 板端使用

~~~
tofctl status --json
tofctl watch --ascii
tofctl set resolution=16 freq_hz=60
tofctl set resolution=64 freq_hz=15 hflip=1 rotate_deg=90
tofctl save
tofctl scan
tofctl sleep
tofctl wake
tofctl reset
~~~

status 查询当前状态，watch 订阅实时数据。set 提交运行参数，save 原子写入磁盘。打开状态流时会唤醒已进入硬件休眠的传感器。自主测距的实际帧率受积分时间影响，HIL 会用二进制帧时间戳计算实测帧率。

模块未接时服务低频探活，两次确认后在后台装载 ST 固件。测距时服务按帧周期调度 SPI 轮询。若帧流停滞，服务重新读芯片 ID，失联后清除旧数据，仍可访问时尝试重载固件。LPn 和供电由 HAT 固定，复位依赖 ST ULD 的软件复位序列。

- `state.sock` 提供 JSON 状态。无有效帧时省略深度矩阵。
- `state-fast.sock` 只发送固定 609 字节的小端帧。使用 `TofBinaryPacket::decode` 校验协议版本与 CRC32。
- `control.sock` 是 DGRAM。客户端绑定返回地址并发送文本指令，再接收 JSON 响应。
- 在调试台的 ToF 标签页查看热力图、3D 深度地形、区域数据和帧率。

以上 socket 位于 `/run/microduck/tof`。状态字段的 online 反映传感器连接状态，valid 反映当前是否有可用帧。单个 zone 的有效状态为 5 或 9，缺失距离记为 -1 mm。`center_mm` 为中心四格中有效距离的平均值。

## C++ 接入

~~~
find_package(MicroDuck CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE microduck::tof)
~~~

~~~
#include <microduck/tof.hpp>

using namespace microduck::tof;

bool start_sensor(LinuxSpidevTransport& spi, TofSensor& sensor, const TofConfig& config) {
    return spi.open(config.device, config.spi_hz) && sensor.soft_stop_and_init() &&
           sensor.apply_config(config) && sensor.start_ranging();
}
~~~

直接访问 SPI3 前先停止板上的 `microduck-tof`，保证总线和传感器由单个进程控制。常规程序可直接订阅 daemon socket。

## 验收

~~~
ctest --test-dir build -R 'tof-driver-test|tof-daemon|fuzz-tof-config' --output-on-failure
python tools/board/hil_bench.py --remote radxa@10.29.0.9 --resource-seconds 60 `--require-tof`
~~~

`--require-tof` 让传感器未接也触发验收失败。HIL 记录二进制帧率、帧间隔 P99、SPI 耗时、序号跳变和有效区占比。默认门限为 ToF CPU 均值 ≤ 3%（单核）、RSS 峰值 ≤ 24 MB、实际帧率 ≥ 目标帧率的 90%，且采集窗口内无序号跳变。
