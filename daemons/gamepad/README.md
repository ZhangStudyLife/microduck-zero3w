# Zero 3W 蓝牙手柄

黑武士 5 Pro 在蓝牙档显示为 `Xbox Wireless Controller`。本机使用 Zero 3W 的 `hci0`，手柄地址为 `15:70:E7:46:45:5C`。换手柄时修改 `/etc/microduck/gamepad.conf` 中的 address 并重启服务。

```bash
gamepadctl watch       # 实时显示摇杆、扳机、方向键和按键
gamepadctl status      # 查看一帧
gamepadctl raw-status  # 查看原始状态字段
gamepadctl rumble 55 45 0 0 400  # 两侧握把振动 400 ms
gamepadctl rumble 0 0 0 0 0       # 立即停震
systemctl status microduck-gamepad --no-pager
journalctl -u microduck-gamepad -f
```

已配对的手柄保持在蓝牙档，平时短按 Logo 开机。服务先等手柄主动回连。若蓝牙链路已建立但 3 秒后仍没有输入设备，服务会请求 BlueZ 连接 HID。换主机或重建配对时才长按 Fn＋Logo。退出 `watch` 后服务继续运行。

配对和信任由 BlueZ 保存到系统盘。连接 Zero 3W 的手柄记录位于 `/var/lib/bluetooth/7C:E7:12:05:C4:4F/15:70:E7:46:45:5C/info`，文件仅 root 可读写。板卡开机时，BlueZ 载入该记录，随后 systemd 启动 `microduck-gamepad.service`。

## 构建与安装

安装 `microduck-gamepad` 会一并安装 BSP。服务以 `microduck` 运行，udev 按 Xbox 蓝牙 HID 的 VID:PID 向 input 组授权。守护进程按配置的蓝牙地址选择设备。测试脚本位于 `tools/gamepad_test/test_gamepad.py`。

Zero 3W 的 AIC8800 由 SDIO 驱动加载蓝牙固件。下次开机时，systemd 等到 `wlan0` 设备注册才启动蓝牙复位，此时无需已经连上 Wi-Fi。只有串口返回成功的 HCI Reset 应答才启动 `hciattach`。若日志出现 `AIC8800 did not acknowledge HCI Reset`，可用 `journalctl -b -u rsetup-aic8800-reset@ttyS1` 检查板载芯片的应答。

## 首次配对

先停掉 `microduck-gamepad` 服务，再运行 `bluetoothctl --agent NoInputNoOutput` 交互配对。

```text
power on
pairable on
default-agent
scan bredr
```

看到 `Discovery started` 后，把手柄拨到蓝牙档，长按背面 Fn 和正面 Logo 约 3 秒，灯条快闪就松手。这款手柄的原生蓝牙模式配对时闪金黄色。确认板子扫到 `15:70:E7:46:45:5C Xbox Wireless Controller` 后，执行 `pair 15:70:E7:46:45:5C`，等到 `Pairing successful`。[飞智黑武士 5 Pro 说明书，第 7、9、11 页](https://cdn.shopify.com/s/files/1/0634/4245/2649/files/User_Manual_Vader_5_Pro_compressed.pdf?v=1779271609)

```text
trust 15:70:E7:46:45:5C
scan off
connect 15:70:E7:46:45:5C
info 15:70:E7:46:45:5C
```

`info` 应显示 `Paired: yes`、`Bonded: yes`、`Trusted: yes`、`Connected: yes`。输入 `pairable off` 和 `quit`，回到终端运行 `sudo systemctl start microduck-gamepad`。用 `gamepadctl watch` 确认在线并拨动摇杆，随后普通关机、短按 Logo 开机，再验证一次。

如果已有配对记录，手柄也在原蓝牙档，但 `sudo btmon` 连续显示该地址认证失败（`Authentication Failure (0x05)`），可在手柄已快闪且被扫到时，用 `remove 15:70:E7:46:45:5C` 清除这只手柄的旧记录。等扫描重新发现同一地址，再执行上述配对步骤。单次 `br-connection-page-timeout` 表示寻呼超时，可先唤醒手柄并保留绑定。

如果 `sudo hciconfig hci0 version` 也超时，且 `journalctl -k -b` 中有 `hci0: command ... tx timeout`，板载芯片连本地命令都没有应答。这时应保留手柄配对记录，先恢复 AIC8800，再检查手柄回连。

## 状态接口

本机状态接口使用 `AF_UNIX / SOCK_SEQPACKET`。连接即收到一帧，随后定时接收完整状态。按键、方向键和在线状态变化时立即补发一帧。每帧是一行空格分隔的 `key=value`。

| Socket | 发布频率 | 用途 |
| --- | ---: | --- |
| `/run/microduck/gamepad/state.sock` | 50 Hz | `gamepadctl watch` 和已有 A7Z 客户端 |
| `/run/microduck/gamepad/state-1khz.sock` | 1 kHz | 每毫秒取最新状态的控制程序 |

| 字段 | 含义 |
| --- | --- |
| `state`、`online` | 服务状态。打开输入节点并取得完整状态后，`online=1` |
| `paired`、`trusted`、`connected` | BlueZ 状态，取 1、0 或 -1（未知） |
| `event`、`error` | 当前输入节点、最近错误，空值用 `-` |
| `time_ns` | 发布时的 `CLOCK_MONOTONIC` 纳秒时间 |
| `lx`、`ly`、`rx`、`ry` | 摇杆 [-1, 1]，右、下为正。按设备轴范围缩放 |
| `lt`、`rt` | 扳机 [0, 1] |
| `dx`、`dy` | 方向键 -1、0、1，右、下为正 |
| `buttons` | bit 0～10 为 A、B、X、Y、LB、RB、VIEW、MENU、L3、R3、Logo |

`state-1khz.sock` 还发送 `input_seq` 和 `input_time_ns`。驱动每接收一组有效的 evdev 输入，或在事件队列溢出后完成重同步，就将 `input_seq` 加一。序号在进程重启后从零开始。`input_time_ns` 是最近一次处理该输入的单调时钟时间，离线或尚未读到输入事件时为零。蓝牙链路和控件变化决定输入更新频率，每毫秒发布时沿用最新控件值。

`online=0` 时服务清零所有控件。消费者在 `online=1` 且帧龄为 0～200 ms 时使用控件值，首次收到在线帧时建立按键基准。

运行时由单个事件循环处理 BlueZ 信号、evdev 和本机 Socket。连接稳定时按实际输入事件读 evdev，收到 `SYN_REPORT` 才更新整组控件。evdev 队列溢出时先发布离线状态，再从内核恢复当前控件。输入节点按蓝牙地址和轴能力匹配，设备重连后可以使用新的 event 编号。[BlueZ Device API](https://bluez.readthedocs.io/en/latest/device-api/) · [libevdev 输入事件](https://www.freedesktop.org/software/libevdev/doc/latest/group__events.html)

定时器按最高活跃订阅速率运行，最后一个客户端退出时关闭。控件值变化时才重新格式化这部分内容。Socket 非阻塞，某个订阅者的发送缓冲区写满时断开该订阅者。错过的定时节拍合并到下一次发布。

## 振动接口

`gamepadctl rumble 左握把 右握把 LT RT 毫秒` 控制两个握把马达。强度为 0～100 的整数，时长为 10～2550 ms，按 10 ms 递增。常规调用将 LT 和 RT 设为 0，全零命令立即停震。驱动在到时主动发送一次零强度，新命令替换正在计时的效果。

程序可向 `/run/microduck/gamepad/control.sock` 发送 `AF_UNIX / SOCK_DGRAM` 单条命令，例如 `rumble 55 45 0 0 400`。Linux 客户端先 `bind("")` 分配本地地址，随后可用 `connect`、`send` 和 `recv` 完成一轮请求。内核接受输出报告时返回 `ok duration_ms=400`，参数非法返回 `error=invalid_command`，设备离线或写入失败时返回 `error=errno_<数字>`。服务核对板上设备的蓝牙地址和振动报告格式再写入 hidraw。[Linux HIDRAW 文档](https://docs.kernel.org/hid/hidraw.html)

这只黑武士 5 Pro 在原生蓝牙档枚举为 `045E:02E0`。其 Output Report `0x03` 的字段顺序与 SDL 的 Xbox 蓝牙驱动一致。握把实测可独立振动，手柄固件忽略这份报告的独立 LT/RT 力度。纯扳机命令返回 `error=trigger_rumble_unsupported`，同时请求握把和扳机时执行握把振动，回复中包含 `warning=trigger_rumble_unsupported`。飞智的 USB 配置 HID 接口另有独立马达命令 `0x12`。[SDL 的 Xbox 蓝牙输出](https://github.com/libsdl-org/SDL/blob/main/src/joystick/hidapi/SDL_hidapi_xboxone.c) · [同型号蓝牙实测](https://github.com/FilipVajgand/openvader/blob/main/docs/BLUETOOTH.md#on-a-mac) · [USB 协议记录](https://github.com/FilipVajgand/openvader/blob/main/docs/PROTOCOL.md#commands-used)

## 板上对比

Debian 12、`6.1.84-rt28-zero3w`。两个版本在同一块板上依次读取同一套虚拟 HID 输入，控件保持静止。每种订阅条件测量 25 秒。CPU 以一个核心为 100%，内存取进程 `smaps_rollup`。

| 服务 | CPU 无订阅 | CPU 一个订阅者 | RSS | PSS | 实测发布频率 |
| --- | ---: | ---: | ---: | ---: | ---: |
| A7Z Python 版 | 1.45% | 3.99% | 25.04 MiB | 15.55 MiB | 48.13 Hz |
| Zero 3W C++ 版 | 0.00% | 1.40% | 3.64 MiB | 0.91 MiB | 50.00 Hz |

静止且无订阅者时，C++ 进程在采样窗口内没有发生自愿上下文切换。模拟测试还覆盖了按键和方向键边沿、输入节点热插拔、evdev 队列溢出恢复、BlueZ 退出与重新出现。

另外用虚拟 HID 以 125 Hz 连续变化六个模拟轴，各测 20 秒并保持一个订阅者。C++ 版 CPU 为 2.57%，A7Z Python 版为 10.38%。C++ 版在这次测量中的发布频率为 50.00 Hz，最大帧间隔为 20.42 ms。

## 实物验收记录

2026-11-20，手柄普通开机曾连续出现链路认证失败（`0x05`）。恢复手柄出厂设置并重建绑定后，实测有摇杆和 A 键输入；单独重启 BlueZ 后，手柄使用原密钥重新加密连接，恢复输入。随后一次手柄关机再开机时，AIC8800 的 UART 发生 HCI 命令超时。修正开机顺序后，整板正常重启，`wlan0` 在第 13.38 秒注册，蓝牙在第 13.68 秒收到复位应答，原绑定和 5 GHz 网络都已恢复。该次整板重启后的手柄唤醒仍待实物确认。

2026-11-19，清理认证失败的绑定并重新配对。BlueZ 成功保存经典蓝牙绑定和 HID 服务记录。实测手柄关机后短按 Logo，手柄主动回连，原服务重新打开 `/dev/input/event5` 并恢复 `online=1`。重启板上的 BlueZ 后，已配对、已绑定、已信任状态被重新载入，服务再次恢复在线。

实物采集读到了双摇杆四轴、方向键四个方向和 ABXY。该轮采集中的两只扳机保持零值。

### 1 kHz 状态和振动测试

- 板上用虚拟 HID 以约 1000 Hz 注入 5000 组变化报告，`input_seq` 增加了 5000 次。
- 实物手柄在当前蓝牙档静置时约 100 Hz。连续拨动摇杆的 8 秒内，HCI 抓包和 hidraw 都计到 655 份轴和按键报告，约 82 Hz。厂商公布了 1 kHz 产品规格，这里的实测针对 Zero 3W 上的当前蓝牙连接。[飞智发布规格](https://www.youtube.com/watch?v=vaqxrXpLiaI)
- 手柄在线和摇杆操作期间，1 kHz Socket 实测 999.97 Hz，帧间隔 P99 为 1.11 ms。仅一个高速订阅者且手柄静置时，守护进程占单核 11.73%，PSS 为 0.94 MiB。50 Hz 订阅为 1.30%，无订阅时采样窗口内未测到 CPU 消耗。
- 手柄实物确认双握把会振动。蓝牙抓包确认振动报告和到时的零强度报告，400 ms 和 800 ms 的两组发送间隔分别约为 400.3 ms 和 800.3 ms。随后分别复测了左握把和右握把，均可单独响应。原生蓝牙档的独立 LT/RT 命令无实物反馈。
