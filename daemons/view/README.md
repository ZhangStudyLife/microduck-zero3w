# 网页调试台与 IMU 接口（`microduck-view` / `microduck-imu`）

打开局域网浏览器访问：

```text
http://<板子IP>:8080
```

只要调试台在前台，任意标签页都会让 IMU、ToF 和摄像头同时工作。相机在其他标签下也会采集画面，视频仅在实际拉流时编码和传输。点击相机页的暂停会撤销本窗口的相机预热。详见[前台唤醒与低功耗设计](../../docs/thermal-cooling-design.md)。

- **摄像头**支持 H.264 / H.265 的 WebRTC 和 MSE fMP4 传输，以及独立 MJPEG 流。分辨率、帧率、码率和翻转可在线调整与保存。最多支持 6 个浏览器同时观看，最后一个采集需求释放后 2 秒内停采。
- **IMU** 显示姿态、滤波后的六轴、传感器状态和固件版本。波特率与 50/100 Hz 上报设置在重启后恢复默认值。保存标定只写当前有效标定。
- **手柄**：实时摇杆/按键显示与振动测试。
- **语音**：看实时唤醒与识别字幕、切换唤醒模型、切换云端/本地识别或做 A/B 对比、在线改参数并保存。

### MCU 固件升级

命令行和网页共用 `microduck-imu`。网页控制请求需要同源 IPv4 地址，升级期间要保持电源稳定。

1. 停止运动控制，运行 `bridgectl stop` 核实供电关闭。
2. 从 [Bridge V1 固件发布页](https://github.com/ZhangStudyLife/Microduck_bridge_mcucode/releases) 下载可信的 `.ota.zip`，在 IMU 页查询当前版本，再选择完整 ZIP 并执行升级。
3. 等进度和运行镜像核验完成，再查版本、槽位、CRC32 和确认状态。命令行用法见 [C++ 驱动](../../libs/bridge/README.md)。

## 背后对接的本机接口

`microduck-view` 本身是个轻量桥接服务，把下面几个后台服务的 Unix socket 转成网页接口（SSE 事件流 `/api/events?module=...` 与视频流）：

### MCU（`microduck-imu`）

- `imu/state.sock` 发送 JSON，包括在线状态、有效位、样本年龄、滤波值、诊断和升级进度。
- `imu/state-1khz.sock` 传送主机单调时钟纳秒戳和一帧原始 MDB1 上报。路径保留历史名称，板端计算约 1 kHz，串口数据为 50 或 100 Hz。
- `imu/bridge.sock` 供本机 C++ SDK 使用。调用方不直接打开串口。
- `imu/control.sock` 供网页服务转发配置和升级请求。同源 POST `/api/imu/firmware` 使用空 JSON 对象。向 `/api/imu/flash` 发送 `application/octet-stream` 和完整 ZIP。HTTP 200 仅表示已受理，以事件流中的 `flash.stage=verified` 和运行版本为准。忙时 HTTP 409。

### 其他服务

- **摄像头**：`/run/microduck/cam/{state,control,stream}.sock`，详见 [摄像头文档](../cam/README.md)。
- **手柄**：`/run/microduck/gamepad/{state,control}.sock`，详见 [手柄文档](../gamepad/README.md)。
- **语音**：`/run/microduck/voice/fridayd.sock`（`SOCK_STREAM` NDJSON 事件流），详见 [语音文档](../voice/README.md)。
