# 蓝牙手柄服务（`microduck-gamepad`）

负责通过 Zero 3W 板载蓝牙（`hci0`）读取蓝牙手柄状态并控制握把振动，目前主要适配 **飞智黑武士 5 Pro**（蓝牙档在系统里显示为 `Xbox Wireless Controller`）。

## 首次配对与日常连接

第一次连新手柄，直接跑一键配对命令：

```sh
sudo gamepadctl pair
```

按终端提示把手柄拨到蓝牙档，长按背面 `Fn` + 正面 `Logo` 约 3 秒直到灯条金黄色快闪。工具会自动完成扫描、配对、信任、写入 `/etc/microduck/gamepad.conf` 并拉起服务。

- 想清除旧绑定重新配对：`sudo gamepadctl pair --re-pair`
- 已知 MAC 地址直接指定：`sudo gamepadctl pair 15:70:E7:46:45:5C`

配好之后平时用就行：手柄保持蓝牙档，**短按 Logo 开机**就会自动回连，不需要再按 `Fn`。如果以后换了手柄，重新跑一次 `pair`，或者改 `/etc/microduck/gamepad.conf` 里的 `address=` 再重启 `microduck-gamepad`。

> 如果遇到“手柄关机再开就怎么也连不上”，且执行 `sudo hciconfig hci0 version` 超时，通常是板载 AIC8800 蓝牙芯片问题，别急着删配对记录，先看 [AIC8800 蓝牙排查记录](../../docs/bluetooth-aic8800-notes.md)。

## 常用命令（`gamepadctl`）

```sh
gamepadctl watch                     # 实时可视化看摇杆、扳机和按键（Ctrl+C 退出不影响后台服务）
gamepadctl status                    # 看一帧状态
gamepadctl raw-status                # 看原始 key=value 字段
gamepadctl rumble 55 45 0 0 400      # 左握把 55%、右握把 45% 振动 400 ms
gamepadctl rumble 0 0 0 0 0          # 立刻停震
systemctl status microduck-gamepad   # 查看后台服务状态
journalctl -u microduck-gamepad -f   # 实时看日志
```

### 关于振动参数

命令格式为 `gamepadctl rumble <左握把> <右握把> <LT> <RT> <时长ms>`：

- 力度范围 `0–100`，时长范围 `10–2550` ms（按 10 ms 步进），到时会自动停震；全填 0 立即停止。
- **注意**：黑武士 5 Pro 在蓝牙档**不支持独立扳机（LT/RT）振动**，平时后两位填 `0 0` 就好。只发扳机振动会返回错误，同时发握把和扳机只会震握把。

## 本机程序怎么接（IPC）

### 读取手柄状态

两个状态 socket 都是 `AF_UNIX / SOCK_SEQPACKET`，每帧是一行空格分隔的 `key=value`。连上立刻给一帧，按键/方向键或在线状态变化时也会立刻补推：

| Socket | 推送频率 | 适用场景 |
| --- | :---: | --- |
| `/run/microduck/gamepad/state.sock` | 50 Hz | 一般工具、网页调试台 |
| `/run/microduck/gamepad/state-1khz.sock` | 1 kHz | 高频控制循环（额外多两个字段 `input_seq`、`input_time_ns`） |

主要字段：

| 字段 | 说明 |
| --- | --- |
| `state` / `online` | 服务阶段；真正拿到输入设备后 `online=1`，离线时所有轴和按键会清零 |
| `paired` / `trusted` / `connected` | BlueZ 状态：`1` 是，`0` 否，`-1` 未知 |
| `lx` `ly` `rx` `ry` | 左右摇杆，范围 `[-1, 1]`，右和下为正 |
| `lt` `rt` | 左右扳机，范围 `[0, 1]` |
| `dx` `dy` | 方向键，`-1 / 0 / 1`，右和下为正 |
| `buttons` | 位掩码，bit 0–10 依次是 `A B X Y LB RB VIEW MENU L3 R3 Logo` |
| `time_ns` | 发送时的 `CLOCK_MONOTONIC` 纳秒时间戳 |

> 消费端判断输入有效的方法：`online=1` 且当前时间减去 `time_ns` 在 200 ms 以内。

### 触发振动

向 `/run/microduck/gamepad/control.sock`（`AF_UNIX / SOCK_DGRAM`，客户端需先 `bind("")`）发送文本命令，比如 `rumble 55 45 0 0 400`。成功回 `ok duration_ms=400`，失败回 `error=...`。
