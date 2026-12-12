# Zero 3W 前台唤醒与低功耗

打开板子 IPv4 地址上的 View 时，**相机从任意前台标签页开始采集**。没有观看者时，`camd` 直接归还图像缓冲区，暂停编码。浏览器只订阅当前模块的数据。摄像头页上的暂停按钮会撤销本窗口的相机需求，其他窗口或板上程序仍可独立使用设备。

## 谁在使用设备

HTML 在加载 JS、CSS 的同时发出第一次同源 `POST /api/view/presence`。每个文档用独立的 32 位小写十六进制 `id`，每次请求递增 `seq`。`visible` 由页面可见性和 `pagehide`、`pageshow` 决定，`camera` 表示本页面是否需要相机。没有键鼠活动时仍可持续观察。

前台每秒更新一次，响应包含与只读 `GET /api/thermal` 相同的温控数据。页面隐藏时立即发送 `visible=false` 并关闭播放器和 SSE。未收到离开通知时，服务器在最后一次更新 3 秒后回收该页。SSE、HTTP 视频和 WebRTC offer 通过查询参数 `page=<id>` 关联到页面，暂停时只关闭该页的视频。原有未带 `page` 的独立客户端仍按各自连接管理。读取静态文件和查询温度不会触发预热。

| 设备 | 有前台页面 | 最后一个需求消失后 |
| --- | --- | --- |
| AT32 IMU | View 共享普通状态口，100 Hz。快速口供独立消费者按需使用 | 每 150 ms 检查接收计数。按最多 20 帧的周期清空无人消费的串口数据，1 kHz 时为 20 ms，避免内核队列被填满。恢复时再次清空积压 |
| VL53L8CX | View 共享普通状态口，默认 8×8、15 Hz | 按 `idle_sleep_ms` 休眠，随包默认 5000，保留旧配置的 0 表示持续测距 |
| IMX219 | View 共享一条 `warm.sock` 预热连接，实际观看才使用 `stream.sock` | 无视频消费者立即停编码，预热和视频连接均释放后 2 秒内停采 |

打开传感器页时，View 计入服务端缓存停留时间，过期快照不回放。前台 IMU 和 ToF 的 SSE 发送缓冲区暂时堵塞时跳过中间帧，恢复后继续发送最新状态。快速口和手柄事件不合并。

ToF 的 `sleeping` 表示等待接入，`power_saved` 才表示正常硬件休眠。相机的 `idle` 仅表示尚未采集，`warming` 正在准备，`ready` 已取得完好帧，`streaming` 正在输出。掉线或启动失败不影响其他设备的订阅。

语音保留单线程推理、VAD 和 400 ms 起音回溯。运动控制默认禁用，已运行的 50 Hz 控制循环独立于 View。应用不修改 CPU 频率约束、无线省电或内核温控设置。

## 验证方法

1. 保持三路接入、关闭 View 和其他订阅，运行 `python tools/board/hil_bench.py --remote radxa@10.29.0.9 --resources-only --resource-seconds 600 --out out/idle.json`。对比同工况的最后 120 秒温度均值、峰值、可用内存和 `resources.cpu_residency_pct`。频点占比来自内核累计计数差值，计数不可用时保留空结果。功率需要另接功率计测量。
2. 查看调试台的当前频率、允许上限与硬件最高频率。仅当 CPU 散热设备的 `cooling_state` 大于 0 时显示温控降频。空闲时当前频率降低是正常现象。
3. 在同一浏览器标签中分别打开 `/#imu`、`/#tof`、`/#cam`，每次冷启动前等待设备回到待机。热切换在保持网页前台时进行。页面用 User Timing 记录 `microduck.interactive`、`microduck.cold.*` 和 `microduck.switch.*`，单位为毫秒。每项最近 30 条保存在本标签的 sessionStorage，控制台输出样本数、P50、P95 和最大值。
4. IMU 和 ToF 以有效帧完成画布绘制为准，视频优先使用 `requestVideoFrameCallback`，不支持时用 `loadeddata`，MJPEG 使用图像加载事件。HTTP 数据到达时间与浏览器显示时间分别记录。

## 设计依据

沿用 Pollen Robotics 的[按需处理与空闲负载分析](https://github.com/pollen-robotics/microduck/blob/main/docs/project/idle-cpu.md)和[频率上限、散热状态读取方法](https://github.com/pollen-robotics/microduck/blob/main/robotd/src/soc.rs)。[官方 Zero 3W 实测](https://github.com/pollen-robotics/microduck/blob/main/docs/project/tof-on-demand.md)保留连续测距。这里的 SPI 测距服务已支持硬件休眠和快速唤醒，继续通过订阅控制它的生命周期。
