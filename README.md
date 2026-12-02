# MicroDuck Zero 3W

在 Radxa Zero 3W 的官方 Debian 12 Bookworm 镜像上运行这一行即可安装整套软件：

```sh
sudo sh -c 'install -d -m 0755 /etc/apt/keyrings && curl -fsSL https://zhangstudylife.github.io/microduck-zero3w/microduck.gpg -o /etc/apt/keyrings/microduck.gpg && echo "deb [signed-by=/etc/apt/keyrings/microduck.gpg] https://zhangstudylife.github.io/microduck-zero3w/ ./" > /etc/apt/sources.list.d/microduck.list && apt update && apt install -y microduck-zero3w-full'
```

首次安装完成后执行 `sudo reboot`，让设备树和串口配置生效。后续升级直接运行 `sudo apt update && sudo apt upgrade`。

目标平台为 Radxa Zero 3W、RK3566、Debian 12 Bookworm arm64。整机包安装六个应用服务。摄像头、IMU、蓝牙手柄、语音和网页调试台默认启动，`microduck-control.service` 默认禁用，手动启用后由 `robotd` 接管 S288 总线。

- [架构、包清单与构建步骤](docs/architecture.md)
- [摄像头](daemons/cam/README.md) · [手柄](daemons/gamepad/README.md) · [语音](daemons/voice/README.md) · [网页与 IMU 协议](daemons/view/README.md)
- [舵机服务、关节标定与手动启用](daemons/control/README.md)
- [语音运行库打包](packaging/speech-runtime/README.md) · [rsdk CLI 镜像](image/rsdk/README.md)
- [AIC8800 排查记录](docs/bluetooth-aic8800-notes.md) · [无线启动验收](tools/radio-audit/README.md)

重启后运行 `microduck-tools` 提供的 `microduck-selftest`。它检查五个自启应用、蓝牙服务与 hci0、Unix socket、硬件组、默认启动项的八个 overlay 和串口，以及网页、相机和语音状态。它也核对舵机 unit 已安装。默认禁用时显示 `SKIP`，启用后要求服务为 `active` 且 `control/control.sock` 存在。

命令在临时目录验证 `microduck.list` 的签名和包索引，离线验收可加 `--offline`。可选外设未连接时显示 `SKIP`，必检项失败时返回非零退出码。

```sh
sudo -u microduck microduck-selftest
```

网页调试台使用板子局域网 IPv4 地址的 8080 端口。全新系统首次使用蓝牙手柄时运行 `sudo gamepadctl pair` 一键完成配对、信任和配置写入。云端语音密钥和手柄地址的格式见 `/etc/microduck/secrets.env.example` 和 `/etc/microduck/gamepad.conf.example`。首次配置密钥时以 root 和 0600 权限创建 `secrets.env`。

`microduck-tools` 还提供 `microduck-asr-model`，直接运行可列出六个可选离线识别模型。按需安装一个模型，例如 `sudo microduck-asr-model cpu-zipformer-small`。工具从 sherpa-onnx 上游下载，并在写入 `/usr/share/microduck/models/asr` 前逐项验证 SHA-256。再次运行会先核对已安装文件。整机安装默认携带唤醒与 VAD 模型。

BSP 通过 systemd 配置硬件看门狗，目标超时为 30 秒。journal 跨重启保留，持久日志空间限制为 200 MiB，内存日志为 64 MiB。管理员可在 `/etc/systemd/system.conf.d/` 和 `/etc/systemd/journald.conf.d/` 用排序靠后的配置覆盖。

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
