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

## 背后对接的本机接口

`microduck-view` 本身是个轻量桥接服务，把下面几个后台服务的 Unix socket 转成网页接口（SSE 事件流 `/api/events?module=...` 与视频流）：

### IMU（`microduck-imu`）

- **`/run/microduck/imu/state.sock`**（`SOCK_SEQPACKET`）：50 Hz 推一帧 JSON 状态。`age_ms` 是数据新鲜度，`-1` 表示还没收到数据。
- **`/run/microduck/imu/state-1khz.sock`**（`SOCK_SEQPACKET`）：按模块实际输出速率原样转发。每条消息前 8 字节是小端 `uint64` 的 `CLOCK_MONOTONIC` 接收时间（纳秒），后面紧跟完整的 AT32 `01` 原始遥测帧（`A5 5A ... CRC16`）。
- **`/run/microduck/imu/control.sock`**（`SOCK_DGRAM`，客户端需先 bind 本地地址）：发控制命令 `scan`、`debug`、`params`、`set <baud> <rate> <mask>`、`cal <1-5>` 或 `save`，回一帧 JSON。

### 其他服务

- **摄像头**：`/run/microduck/cam/{state,control,stream}.sock`，详见 [摄像头文档](../cam/README.md)。
- **手柄**：`/run/microduck/gamepad/{state,control}.sock`，详见 [手柄文档](../gamepad/README.md)。
- **语音**：`/run/microduck/voice/fridayd.sock`（`SOCK_STREAM` NDJSON 事件流），详见 [语音文档](../voice/README.md)。
