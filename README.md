# MicroDuck Zero 3W

MicroDuck 在 **Radxa Zero 3W**（RK3566，Debian 12 Bookworm arm64）上的板端软件集合，包含摄像头、IMU、蓝牙手柄、语音、舵机控制和网页调试台。

## 安装与升级

使用 V1 桥板时先看 [C++ 驱动与接线](libs/bridge/README.md)。本分支的 `bridgectl`、`microduck-imu`、`microduck-control`、SDK 和 BSP 需要配套构建。已发布的旧 APT 软件源尚未包含这些改动。

以下命令在 Zero 3W 官方 Debian 12 系统安装 APT 稳定版。

```sh
sudo sh -c 'install -d -m 0755 /etc/apt/keyrings && curl -fsSL https://zhangstudylife.github.io/microduck-zero3w/microduck.gpg -o /etc/apt/keyrings/microduck.gpg && echo "deb [signed-by=/etc/apt/keyrings/microduck.gpg] https://zhangstudylife.github.io/microduck-zero3w/ ./" > /etc/apt/sources.list.d/microduck.list && apt update && apt install -y microduck-zero3w-full'
```

**第一次装完必须重启一次**（`sudo reboot`），让设备树和串口配置生效。以后升级正常 `sudo apt update && sudo apt upgrade` 就行。

## 装完怎么上手

- **先跑一遍自检**：检查系统服务、蓝牙、设备树、网页和软件源是否正常（板子没联网可以加 `--offline`；没接的外设会跳过，不算报错）：
  ```sh
  sudo -u microduck microduck-selftest
  ```
- **打开网页调试台**：浏览器访问 `http://<板子IP>:8080`，能直接看相机画面、IMU 姿态、手柄按键和语音状态，也能在线改参数。
- **配对手柄**：
  ```sh
  sudo gamepadctl pair
  ```
- **配置豆包云端语音（可选）**：参考 `/etc/microduck/secrets.env.example` 创建 `/etc/microduck/secrets.env`（属主 `root:root`，权限 `0600`），填上 `DOUBAO_API_KEY` 后重启语音服务即可。
- **装更多离线语音识别模型（可选）**：默认已随 `microduck-voice-models` / `microduck-asr-default` 内置中英双语唤醒（`sherpa-zhen-c16-int8`）、Silero VAD 和轻量中英流式识别模型（`cpu-zipformer-small`）。运行 `microduck-asr-model` 可以查看全部可选模型列表，按需下载（默认优先走 `hf-mirror.com` 国内单文件镜像，支持 `--mirror` / `--url` / `--from` 及 `/etc/microduck/asr-mirrors.conf` 自定义源），例如：
  ```sh
  sudo microduck-asr-model vad-paraformer
  ```
- **63astra 运动控制**。从 8080 网页的「运动控制」进入，扶稳机身后点击「零力矩观察」。服务默认禁用，网页通过专用 socket 显式连接。首次使用参见 [R4 标定和装配检查](daemons/control/README.md)。

> 装好之后，所有命令行工具（`camctl`、`gamepadctl`、`robotctl`、`fridayctl` 等）都自带 bash Tab 补全。

## 板端服务一览

| 服务 | 作用 | 默认开机自启 | 文档 |
| --- | --- | :---: | --- |
| `microduck-cam` | IMX219 摄像头采集与硬件编码 | 是 | [摄像头](daemons/cam/README.md) |
| `microduck-imu` | MCU 桥、IMU、三路舵机和升级 | 是 | [网页与 IMU 接口](daemons/view/README.md) |
| `microduck-tof` | VL53L8CX SPI 8×8 / 4×4 测距与热插拔 | 是 | [`tofctl` 与接线说明](daemons/tof/README.md) |
| `microduck-gamepad` | 蓝牙手柄读取与振动 | 是 | [蓝牙手柄](daemons/gamepad/README.md) |
| `microduck-voice` | 本地语音唤醒与识别 | 是 | [语音服务](daemons/voice/README.md) |
| `microduck-view` | 8080 端口网页调试台 | 是 | [网页调试台](daemons/view/README.md) |
| `microduck-control` | 通过 MCU 发送 S288 关节控制组 | 否（手动启用） | [舵机控制](daemons/control/README.md) |

## 更多文档

- [系统架构、打包与构建](docs/architecture.md)
- [日常降温与热设计](docs/thermal-cooling-design.md)
- [语音唤醒板端实测](daemons/voice/BENCHMARK_REPORT.md)
- [AIC8800 蓝牙断连卡死踩坑记录](docs/bluetooth-aic8800-notes.md)
- [S288 14 轴单总线丢包排查与软件修复记录](docs/s288-bus-signal-notes.md)
- [Wi-Fi / 蓝牙重启稳定性测试](tools/radio-audit/README.md)
- [语音运行库打包](packaging/speech-runtime/README.md) · [rsdk 无桌面镜像制作](image/rsdk/README.md)

## V1 桥板与 C++ 接口

[嘉立创 EDA 硬件](https://github.com/ZhangStudyLife/Microduck_bridge_V1/tree/jlc-production-20261221) · [GCC 固件和 OTA](https://github.com/ZhangStudyLife/Microduck_bridge_mcucode) · [C++ SDK、接线和联调](libs/bridge/README.md)

Zero 3W 通过 UART5 M1 与 AT32F402 桥板通信。`microduck-imu` 持有串口，姿态、舵机和 OTA 共用它。`bridgectl version` 检查连接，`bridgectl sample` 读取姿态，`bridgectl stop` 关闭舵机供电。其他程序链接 `microduck::bridge`。
