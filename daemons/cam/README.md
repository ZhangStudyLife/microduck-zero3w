# 摄像头服务（`microduck-cam`）

管理板载 IMX219 摄像头，用 RK3566 的 RKISP + MPP 硬件编码输出 H.264、H.265 或 MJPEG。

任何前台 View 页面都能预热相机。预热时保持采集，收到视频请求或 `camctl snap` 才编码。没有预热连接和视频订阅者后，2 秒内关闭硬件。

默认参数为 **1920×1080、30 fps、H.264、2000 kbps、GOP 30、JPEG 质量 75**，配置文件在 `/etc/microduck/cam.conf`。

## 常用命令

```sh
systemctl status microduck-cam     # 看服务是否正常
camctl status                      # 看当前参数、实际帧率/码率和订阅人数（加 --json 看原始 JSON）
camctl watch                       # 持续刷新状态

# 实时改参数（立即生效，不重启服务）
camctl set --res 800x600 --fps 15 --codec mjpeg --quality 80 --hflip 1 --vflip 0
camctl set --codec h264 --bitrate 2000 --gop 30

camctl save                        # 把当前参数写入 /etc/microduck/cam.conf，重启后保持
camctl keyframe                    # 强制立刻出一帧 H.264/H.265 关键帧
camctl snap frame.jpg              # 抓一帧保存（按当前编码格式保存 JPEG 或 H.264 IDR）
```

> 说明：`hflip` / `vflip` 在 H.264 和 H.265 模式下是硬件直接翻转的；切到 MJPEG 时，画面由网页或客户端自己镜像。

## 本机程序怎么接（IPC）

Socket 都在 `/run/microduck/cam/` 下（`microduck` 组成员可访问）：

- **`control.sock`**（Unix DGRAM）：发控制指令 `status`、`set key=value ...`、`keyframe`、`save`，回一段 JSON（含 `ok`、`status` 或 `error`）。
- **`state.sock`**（Unix SEQPACKET）：连上就推一条 JSON 状态，之后每 500 ms 或状态变化时推送。
- **`warm.sock`**（Unix SEQPACKET）用连接维持采集，断开释放，无需发送数据。状态中的 `warmers` 和 `viewers` 分别统计预热连接和视频订阅，`capturing` 表示硬件正在采集，`streaming` 表示有视频订阅者。
- **`stream.sock`**（Unix SEQPACKET + 共享内存 `memfd`）：先发协议头和只读 `memfd`，之后每帧发一个帧描述结构体。具体字段定义看 `libs/ipc/include/microduck/ipc/cam_ipc.hpp`，调用例子可以直接参考同目录的 `camctl`。
