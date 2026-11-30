# Zero 3W 无线启动验收

板卡从 `10.29.0.9` 登录，调试口为 `COM15`，串口速率为 `115200`。验收前从 SSH 和串口读取并比较 boot ID，以确认这两条路径连接的是同一块板。

## 2026-11-20 夜间验收

- 本批从北京时间 02:48 开始，计划 50 次正常软件重启。轮间间隔 340 秒，最后一轮完成后继续监测 1800 秒。普通电源和串口无法自动断开 5 V，本批实际断电再上电次数单独记为 0。
- 每轮按新 boot ID 计数。主机从 Wi-Fi 路径完成 SSH 登录，在板上确认 `wlan0`、无线关联、IPv4 和默认路由。SSID 单独记录，用于识别 `AVS_5G` 与备用 `AVS`。
- 每轮执行一次 HCI 版本读取，记录 AIC8800 复位结果、手柄绑定及当前输入状态。手柄只有实际连接并恢复输入时才算在线。
- 正常重启结束后每 20 秒从 Windows 端检查 SSH 握手，重启窗口的计划中断单独记录。此探测会产生网络流量，最后一轮的观测属于有探测流量的持续运行。
- 超过启动窗口仍无法从 SSH 验证时，从 COM15 查询网络和内核状态。主机每轮保存取证文件，板上启用持久 journal，后续可查看前一次启动的日志。

运行记录在 [本批事件日志](results/20261120-024807/events.jsonl)。各轮的关联、DHCP、复位和内核日志保存在同目录下的 `*-ssh.log` 或 `*-serial.log`。脚本结束后生成 `summary.json`。时间字段使用北京时间，板内日志方括号里的时间从当次内核启动起算。

## 本批结果

北京时间 06:26 测试停止。前 38 轮均连回 `AVS_5G`，取得 `10.29.0.9/16`，完成 SSH 登录，并通过蓝牙 HCI 版本读取。内核启动后 15.86 至 18.27 秒关联，15.90 至 18.32 秒取得 DHCP 地址。第 39 轮失联，停止后续 11 轮。轮间共 570 次 SSH 握手探测，全部成功。手柄绑定在已确认启动中均保留，手柄输入尚未完成实物验收。[本批结果](results/20261120-024807/验收结果.md)

第 39 轮在 06:23:34 提交重启请求，约 4 秒后串口记录到上一轮关机时的两条 HCI 消息，其中包括 `Opcode 0x0c03 failed: -49`。39 个重启串口文件都能看到这条消息，前 38 个随后正常启动。第 39 个后面没有读到当次 Linux 登录提示，也没有 SSH 或新 boot ID。复查时 Windows 的 WLAN 路由正常，到 `10.29.0.9` 的邻居解析失败，COM15 发回车收到 0 字节。现有记录无法确定板子停在关机、SoC 重启、引导加载器，还是 Linux 串口就绪之前。新版验收脚本会从发出重启请求前开始保存完整串口文本和原始字节。[第 39 轮串口](results/20261120-024807/039-console.log) · [串口探测超时](results/20261120-024807/039-serial.log)

板子没有可远控的供电开关，现场暂时无法断电。故障后的上电测试和剩余轮次等待板子恢复。恢复后可先检查 `journalctl --list-boots` 和 `/sys/fs/pstore`，确定故障时是否进过内核。若能复现，可保留当前 RT 配置，针对已安装的厂商内核做重启对照。若要处理无人值守的整板停机，需先核对 RK3566 硬件看门狗在当前内核是否可用，并实测它覆盖的重启阶段。[systemd 硬件看门狗](https://www.freedesktop.org/software/systemd/man/latest/systemd-system.conf.html#Hardware%20Watchdog)

## 本板驱动核对

| 项目 | 本板实测 |
| --- | --- |
| Wi-Fi 总线 | SDIO，设备 `c8a1:0082` 由 `aicwf_sdio` 绑定。另一 SDIO 功能 `c8a1:0182` 由 `aicbsp_sdio` 绑定 |
| 蓝牙 | `ttyS1`，H4 UART，1500000 baud，硬件流控 |
| 内核 | `6.1.84-rt28-zero3w`。当前加载的无线模块 vermagic 与 RT 内核一致 |
| Radxa 软件包 | `aic8800-sdio-dkms`、`aic8800-firmware` 为 `5.0+git20260123.5f7be68d-11`。DKMS 状态列出的两个内核是厂商内核，当前 RT 的模块存在于该内核的 `updates/dkms` |
| 网络管理 | `wlan0` 由 NetworkManager 管理，systemd-networkd 将其列为 unmanaged。`AVS_5G` 自动连接优先级 30，`AVS` 优先级 10 |
| 蓝牙启动 | `wlan0` 注册后执行复位。收到完整 HCI Reset 成功应答，再启动 `hciattach` |

第一轮内核启动后第 13.19 秒注册 `wlan0`，第 13.45 秒确认蓝牙复位，第 16.25 秒关联 5 GHz，第 16.29 秒拿到 DHCP 地址。Windows 端从发出重启请求到验证新启动共 45.84 秒。

## 厂商资料与同类故障

- Radxa 原理图显示 BL-M8800DS2 的 Wi-Fi 走 SDIO，蓝牙走 UART。板端连接两个不同的内核接口，仍由同一无线模组提供。排查时同时看 SDIO 枚举、固件加载、UART 应答、Wi-Fi 关联和 DHCP。[Zero 3W 原理图](https://dl.radxa.com/zero3/docs/hw/3w/radxa_zero_3w_schematic_v1.12_20250116.pdf)
- Radxa 社区有人在更新旧版镜像后丢失无线接口，排查指向 SDIO 与 USB 驱动配置包选错。已核对本板实际使用 SDIO，RT 内核使用匹配的模块。上游发布说明包含 SDIO 蓝牙补丁加载和特定路由器兼容修复，换包需要针对同一总线、内核和故障签名验证。[Radxa 社区](https://forum.radxa.com/t/radxa-zero-3w-wifi-problem/25430) · [AIC8800 发布记录](https://github.com/radxa-pkg/aic8800/blob/main/src/Release_Note.md)
- 上游 #21 报告同型号的 SDIO `bus down`。#84 的后续报告给出了 `cmd timed-out`、`cmd queue crashed` 和 `-EPIPE` 的故障链路，作者的 USB 恢复方法是在另一个型号和 STA+AP 场景验证。本板安装的 SDIO 源码也包含进入命令队列崩溃状态的路径，若夜测出现这些签名，应以本板的串口和内核记录判断。[SDIO bus down](https://github.com/radxa-pkg/aic8800/issues/21) · [命令队列崩溃](https://github.com/radxa-pkg/aic8800/issues/84)
- Radxa 社区有人在外设断开后遇到相同的 HCI `tx timeout`。同一讨论还验证了厂商镜像经 rsetup 更新后重新出现正确的 `ttyS1`。本板已经能用正确的 UART 启动，并实测过 GPIO 蓝牙复位无法恢复的运行时故障。串口完整应答适合判断控制器是否可用，仍要单独验证手柄实际回连。[Zero 3W 蓝牙讨论](https://forum.radxa.com/t/bluetooth-not-working-zero-3w-official-os/24072)
- 同型号社区也有更新旧版 Bullseye 镜像后停在开机的案例。该用户反馈通过 rsetup 更新后恢复。本板使用 Bookworm 和定制 RT 内核，已安装的 SDIO 驱动、固件和配置包版本均与本机 APT 索引里各自的候选版本一致。[同型号启动故障及解决记录](https://forum.radxa.com/t/zero-3w-fails-to-reboot-after-initial-configuration/27838)
- AqualinkD 设备的维护脚本把 NetworkManager 的 Wi-Fi 省电设为 `2`，并有禁用蓝牙服务的选项。本板夜测起始时 `iw` 显示 Wi-Fi 省电开启，蓝牙同时运行。若出现空闲后失联，可针对省电单独做对照，保持同一个 SSID、内核和蓝牙配置。[AqualinkD 的 Zero 3W 实机维护脚本](https://github.com/aqualinkd/AqualinkD-kit-tools/blob/main/radxa-patch-update)

板子启动上网后，可以用 `journalctl --list-boots` 查找出问题的启动，再用 `journalctl -b -1 -k` 和 `journalctl -b -1 -u NetworkManager -u wpa_supplicant -u rsetup-aic8800-reset@ttyS1` 查看上一轮；更早的记录可改用对应 boot ID。
