# 网页调试台与 IMU 接口（`microduck-view` / `microduck-imu`）

打开局域网浏览器访问：

```text
http://<板子IP>:8080
```

不用额外装客户端，网页里直接就能看和调：

- **摄像头**：实时画面（H.264 / H.265 支持 WebRTC 和 MSE fMP4 两种模式，可自由切换；MJPEG 走独立流）以及分辨率、帧率、码率、翻转等在线调整与保存。最多支持 6 个浏览器同时观看，全关掉后相机 2 秒内自动休眠。
- **IMU**：实时姿态与数据，支持串口波特率、输出频率、校准和写入 Flash（注意点“保存到 Flash”会把串口配置和校准参数一起存进模块）。
- **手柄**：实时摇杆/按键显示与振动测试。
- **语音**：看实时唤醒与识别字幕、切换唤醒模型、切换云端/本地识别或做 A/B 对比、在线改参数并保存。

> **两个小注意**：
> 1. 网页的调试控制接口（`/api/<模块>/<动作>`）限制只能从板子 IPv4 地址的同源页面发起。
> 2. 如果要跑命令行工具（比如 `at32-imuctl`）直接连 IMU 串口，先停掉后台服务，用完再拉起来，避免抢串口：
>    ```sh
>    sudo systemctl stop microduck-imu
>    # ...执行串口操作...
>    sudo systemctl start microduck-imu
>    ```

### AT32 串口固件升级

在网页的 **IMU → IMU 固件** 面板点「查询固件」可查看运行镜像大小和 CRC32。选择 `.imu` 并点「升级固件」，由持有串口的后台服务接管传输。面板显示已传字节数，直到启动应用并读回镜像标识。失败后重新选择同一包发起升级，可从已完成的页续传。

把 AT32F405_IMU 固件构建产物 `AT32F405_IMU.imu` 放到 Zero 3W 上。J2（IMU1）接 `/dev/ttyS3`，J4（IMU2）接 `/dev/ttyS5`。升级期间该 IMU 暂停输出姿态，默认由 `microduck-imu` 占用的 J2 按下面的顺序操作。

```sh
sudo systemctl stop microduck-imu
sudo at32-imuctl --device /dev/ttyS3 firmware
sudo at32-imuctl --device /dev/ttyS3 flash ./AT32F405_IMU.imu
sudo systemctl start microduck-imu
```

`flash` 校验升级包后自动识别应用或 115200、8N1 的 Bootloader。应用波特率已知时，可用 `--baud` 指定优先探测的速率。退出码为 0 表示已从重新启动的应用读回一致的镜像大小和 CRC32。若传输中断，用同一个 `.imu` 文件重跑，已写完的页可续传。

`firmware` 使用当前应用波特率查询大小和 CRC32；旧应用返回结果 8 时，先通过 SWD 安装 Bootloader。

首次给旧板安装 Bootloader 时，按 AT32 固件仓库的说明使用 SWD 按扇区烧录 `AT32F405_IMU_factory.hex`，也可以先刷 `AT32F405_IMU_bootloader.hex`，再用 `flash` 安装应用。保留最后的标定与串口配置页，首次烧录时关闭整片擦除。

## 背后对接的本机接口

`microduck-view` 本身是个轻量桥接服务，把下面几个后台服务的 Unix socket 转成网页接口（SSE 事件流 `/api/events?module=...` 与视频流）：

### IMU（`microduck-imu`）

- **`/run/microduck/imu/state.sock`**（`SOCK_SEQPACKET`）：50 Hz 推一帧 JSON 状态。`age_ms` 是数据新鲜度，`-1` 表示还没收到数据。
- **`/run/microduck/imu/state-1khz.sock`**（`SOCK_SEQPACKET`）：按模块实际输出速率原样转发。每条消息前 8 字节是小端 `uint64` 的 `CLOCK_MONOTONIC` 接收时间（纳秒），后面紧跟完整的 AT32 `01` 原始遥测帧（`A5 5A ... CRC16`）。
- **`/run/microduck/imu/control.sock`**（`SOCK_DGRAM`，客户端需先 bind 本地地址）：发控制命令 `scan`、`debug`、`params`、`set <baud> <rate> <mask>`、`cal <1-5>` 或 `save`，回一帧 JSON。

通过 `control.sock` 发送 `firmware` 查询应用的 `0x0D` 标识，成功返回 JSON 整数 `size`、`crc32`。升级请求为一个数据报，由 ASCII 前缀 `flash ` 和完整升级包组成。成功应答表示已受理。升级期间控制请求返回 `busy`，姿态暂停，`state.sock` 持续发布 `flash.stage/written/total/result/errno`。阶段为 `idle`、`flashing`、`verified` 或失败的协议步骤。失败时正数为 MCU 结果，−1 对应主机 errno。结束后服务重新探测串口。

网页接口为同源 POST。向 `/api/imu/firmware` 提交 JSON `{}`，向 `/api/imu/flash` 提交 `application/octet-stream` 原始包（上限 57356 字节），通过现有 IMU SSE 流跟踪结果。

### 舵机、3D 姿态与策略（`microduck-control`）

舵机页加载 `microduck.json`、`microduck.bin` 和 `viewer3d.js` 绘制机器人，可选中关节查看反馈，或让机身跟随 IMU 姿态。控制服务启用后，`GET /api/events?module=control` 转发 `control/state.sock` 的 25 Hz 快照；`GET /api/control/status_json` 查询单次状态。

策略面板经同源 `POST /api/control/policy` 向 `control/control.sock` 发命令。JSON 的 `action` 支持 `select`（附 `model`）、`dry_run`（实测反馈、零力矩）、`start`（带力矩）、`cmd`（附数值 `vx`、`vy`、`wz`）和 `stop`。面板显示选中模型、当前阶段及停止原因。开发脚本 `tools/export_model.py` 用于离线生成网页模型资源。

### 其他服务

- **摄像头**：`/run/microduck/cam/{state,control,stream}.sock`，详见 [摄像头文档](../cam/README.md)。
- **手柄**：`/run/microduck/gamepad/{state,control}.sock`，详见 [手柄文档](../gamepad/README.md)。
- **语音**：`/run/microduck/voice/fridayd.sock`（`SOCK_STREAM` NDJSON 事件流），详见 [语音文档](../voice/README.md)。
