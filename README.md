# MicroDuck Zero 3W

目标平台为 Radxa Zero 3W、RK3566、Debian 12 Bookworm arm64。应用分为摄像头、IMU、蓝牙手柄、语音和网页调试台五个 systemd 服务。

- [架构、包清单与构建步骤](docs/architecture.md)
- [摄像头](daemons/cam/README.md) · [手柄](daemons/gamepad/README.md) · [语音](daemons/voice/README.md) · [网页与 IMU 协议](daemons/view/README.md)
- [语音运行库打包](packaging/speech-runtime/README.md) · [rsdk CLI 镜像](image/rsdk/README.md)
- [AIC8800 排查记录](docs/bluetooth-aic8800-notes.md) · [无线启动验收](tools/radio-audit/README.md)

运行 `packaging/apt-repo/build-repo.sh out/debs` 可就地生成 APT 索引，供本地使用或发布到 GitHub Pages。配置方法见[架构说明](docs/architecture.md#apt-包源)。

在已配置 MicroDuck 包源的板上安装整套运行环境。

```sh
sudo apt install microduck-zero3w-full
systemctl status microduck-{cam,imu,gamepad,voice,view}
```

网页调试台使用板子局域网 IPv4 地址的 8080 端口。语音云端识别的密钥由管理员写入 /etc/microduck/secrets.env。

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
