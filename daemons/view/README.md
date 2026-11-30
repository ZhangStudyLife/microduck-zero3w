# MicroDuck 网页调试台

在局域网打开 http://板子IPv4:8080。可以直接查看和操作，IMU 页保存到 Flash 会同时写入通信配置和校准参数。

板端网页服务在单线程 libevent 循环内处理 HTTP 和 WebRTC。安装 `microduck-view` 并启动对应数据源。使用直连 IMU CLI 前先停止 `microduck-imu`，结束后再启动服务。

浏览器 IMU 状态平均约 20 Hz，手柄轴值约 25 Hz，按键和方向键变化即时转发。

## 本机接口

- /run/microduck/gamepad/state.sock 沿用手柄服务 50 Hz 的 key=value 接口。
- /run/microduck/imu/state.sock 使用 AF_UNIX / SOCK_SEQPACKET，每条消息是一帧 JSON，按 50 Hz 提供最新状态。age_ms 为接收帧龄，-1 表示暂无数据。status 为最近一次模块配置和状态查询结果。
- /run/microduck/imu/state-1khz.sock 使用 AF_UNIX / SOCK_SEQPACKET。每条消息前 8 字节为小端 uint64 的 CLOCK_MONOTONIC 接收时间（ns），其后为完整 AT32 01 遥测帧 A5 5A ... CRC16。保留模块原始帧号、时间戳、数据掩码和有效标志。按模块实际输出速率转发。发生断连时重新连接并依据模块帧号判断样本间隔。
- /run/microduck/imu/control.sock 使用 AF_UNIX / SOCK_DGRAM。绑定本地回包地址后调用 scan、debug、params、set <baud> <rate> <mask>、cal <1-5> 或 save。每条命令返回一帧 JSON，uncertain 为 true 时可先查询，确认后再决定是否执行下一条命令。
- `/run/microduck/cam/state.sock` 以 2 Hz 推送相机状态。`/run/microduck/cam/control.sock` 接收 status、set、keyframe 和 save。摄像头页的“应用”立即更新运行参数，“保存”将当前配置写入 cam.conf。
- 最多六个网页播放器共享一个 `/run/microduck/cam/stream.sock` 连接，以只读 memfd 取得编码帧。H.264 和 H.265 可选择 fMP4 + MSE（`/api/cam/stream.mp4`）或局域网 WebRTC（`POST /api/cam/webrtc/offer`，ICE-lite、DTLS-SRTP、动态 UDP 端口）。传输选择保存在当前浏览器，切换时立即生效。MJPEG 固定使用 `/api/cam/stream.mjpeg`。WebRTC 收到 DTLS 关闭通知后释放会话，异常断开超过 12 秒后回收。最后一个播放器离开后立即释放连接，camd 在两秒后关闭采集。诊断中的观看人数统计 camd 流客户端，共享连接计为一个。
- `/api/events?module=gamepad`、`/api/events?module=imu`、`/api/events?module=cam` 或 `/api/events?module=voice` 为浏览器状态流。调试请求使用 `/api/<module>/<action>`，限定从板子 IPv4 地址的同源页面发起。
- `/run/microduck/voice/fridayd.sock` 使用 `AF_UNIX / SOCK_STREAM` NDJSON 总线，由 `VoiceBridge` 桥接至网页「语音」页，支持 KWS 模型热切换、ASR / 豆包 ASR 2.0 引擎选择与 A/B 对比、参数在线调节与配置保存。
