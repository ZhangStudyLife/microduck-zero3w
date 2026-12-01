# MicroDuck Zero 3W

在 Radxa Zero 3W 的官方 Debian 12 Bookworm 镜像上运行这一行即可安装整套软件：

```sh
sudo sh -c 'install -d -m 0755 /etc/apt/keyrings && curl -fsSL https://zhangstudylife.github.io/microduck-zero3w/microduck.gpg -o /etc/apt/keyrings/microduck.gpg && echo "deb [signed-by=/etc/apt/keyrings/microduck.gpg] https://zhangstudylife.github.io/microduck-zero3w/ ./" > /etc/apt/sources.list.d/microduck.list && apt update && apt install -y microduck-zero3w-full'
```

首次安装完成后执行 `sudo reboot`，让设备树和串口配置生效。后续升级直接运行 `sudo apt update && sudo apt upgrade`。

目标平台为 Radxa Zero 3W、RK3566、Debian 12 Bookworm arm64。应用分为摄像头、IMU、蓝牙手柄、语音和网页调试台五个 systemd 服务。

- [架构、包清单与构建步骤](docs/architecture.md)
- [摄像头](daemons/cam/README.md) · [手柄](daemons/gamepad/README.md) · [语音](daemons/voice/README.md) · [网页与 IMU 协议](daemons/view/README.md)
- [语音运行库打包](packaging/speech-runtime/README.md) · [rsdk CLI 镜像](image/rsdk/README.md)
- [AIC8800 排查记录](docs/bluetooth-aic8800-notes.md) · [无线启动验收](tools/radio-audit/README.md)

重启后可检查五个服务的状态。

```sh
systemctl status microduck-{cam,imu,gamepad,voice,view}
```

网页调试台使用板子局域网 IPv4 地址的 8080 端口。语音云端识别的密钥由管理员写入 /etc/microduck/secrets.env。

## 构建输入

| 锁文件 | 固定的输入 | 校验依据 |
| --- | --- | --- |
| [image/base.lock](image/base.lock) | Radxa rsdk-b1 官方 KDE 基础镜像资产 | 下载 URL 与 SHA-512 |
| [image/rsdk/rsdk.lock](image/rsdk/rsdk.lock) | CLI 镜像使用的 rsdk 源码 | 仓库、commit 及该提交记录的子模块 |
| [packaging/speech-runtime/runtime.lock](packaging/speech-runtime/runtime.lock) | Sherpa-ONNX 2.0.3 RKNN 与 ONNX Runtime 1.28.2 | 包版本、下载 URL、归档及库和头文件的 SHA-256 |
| [packaging/voice-models/manifest.json](packaging/voice-models/manifest.json) | 唤醒模型、VAD 和仓库内的唤醒词 | 包版本、上游 URL、归档及每个安装文件的 SHA-256 |

两个语音打包脚本各接收一个输出目录，CLI 制镜脚本接收本地 deb 目录和输出目录。首次构建需联网获取锁定的上游文件。[构建步骤](docs/architecture.md#bookworm-arm64-构建准备)

## S288 C++ 驱动

接口：S288Bus::open、close、exchange。
exchange(id, command, timeout_protection, state, wait) 的超时位和主机等待时间必须显式传入。
失败返回 false，errno 表示原因，state 不更新。没有自动保护、重试、重连或回零；关闭串口不发送命令。

S288Command 字段顺序：mode、torque、speed、position、kp、kd。
模式 0 锁定，模式 1 FOC。五参数使用转子端 Nm、rad/s、rad、Nm/rad、Nm*s/rad。
反馈 output_degrees 是独立输出编码器的单圈角度，其余 rotor 字段为转子端物理量。

已验证串口：/dev/serial/by-id/usb-Artery_AT32_Virtual_Com_Port_372D4BC21974-if00

包含 <microduck/s288.hpp>，通过 CMake 的 microduck::s288 目标链接。

零力矩调用示意（应用须检查返回值）：
S288Bus bus;
bus.open(device);
S288State state;
bus.exchange(0, S288Command{1}, false, state, std::chrono::milliseconds(25));
