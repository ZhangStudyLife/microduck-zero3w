# MicroDuck Zero 3W 摄像头

IMX219 以 1920×1080、30 fps 采集。RKISP 居中裁剪和缩放，MPP 从 DMA-BUF 编码 H.264 Main、H.265 Main 或 MJPEG。`hflip` / `vflip` 在 `h264` 和 `h265` 模式下由硬件执行，在 MJPEG 模式下由客户端镜像显示。

## 编译与启动

安装 `microduck-cam` 后，使用 `systemctl status microduck-cam` 查看服务。

默认 1280×720、30 fps、H.264、2000 kbps、GOP 30、JPEG 质量 75，两个方向均不翻转。首个流客户端连接时启动硬件，最后一个断开两秒后关闭。单独查看状态时相机保持空闲。

## 命令

```sh
camctl status --json
camctl watch
camctl set --res 800x600 --fps 15 --codec mjpeg --quality 80 --hflip 1 --vflip 0
camctl snap frame.jpg
camctl set --codec h264 --bitrate 2000 --gop 30
camctl keyframe
camctl snap frame.h264
camctl save
```

省略 `--json` 可读简要状态。`snap` 保存当前编码的一张 JPEG 或带 SPS/PPS 的 H.264 IDR。`set` 立即生效，`save` 原子替换 `/etc/microduck/cam.conf`，供下次启动读取。

## 本机 IPC

套接字位于 `/run/microduck/cam/`，由 `microduck` 组成员访问。每次收发一条完整消息。

- `control.sock` 为 Unix DGRAM。客户端先绑定本地地址，发送 `status`、`set key=value ...`、`keyframe` 或 `save`。JSON 回复含 `ok`，查询和设置成功时带 `status`，失败时带 `error`。
- `state.sock` 为 Unix SEQPACKET。连接时收到一条 JSON，之后每 500 ms 及状态变化时推送。`actual_fps` 和 `actual_kbps` 统计最近一秒已发布的帧。`dropped` 计入损坏或编码失败的帧，按目标 fps 主动跳过的帧不计入。`age_ms` 从最近一帧发布时算起，无帧为 -1。
- 流协议 v2 通过 Unix SEQPACKET 先发送 16 字节的 CamStreamInit 和一个 SCM_RIGHTS memfd，再发送 40 字节的 CamFrameDesc。布局见 cam_ipc.hpp。cam、camctl 与 view 需一起升级。
- memfd 前 8 × 512 KiB 保存编码帧，尾部 8 个小端 uint64_t 分别保存各槽的发布序号。写入期间槽序号为 0。读端按描述复制到私有缓冲，并在复制前后核对发布序号，过期帧直接丢弃。H.264/H.265 遇到序号缺口后从关键帧恢复。MPP 输入、输出各等待最多 500 ms，超时会关闭本次采集，下次订阅时重新打开。
- H.264 和 H.265 通过 `CAM_FRAME_KEYFRAME` 标出带参数集的 IDR，所有 H.265 帧都带 `CAM_FRAME_H265`，JPEG 带 `CAM_FRAME_MJPEG`。热切换后按描述里的尺寸、标志和配置代数处理新帧。大于单槽的包整帧丢弃。
