# AIC8800 蓝牙手柄断连后卡死踩坑记录

> **一句话结论**：Zero 3W 板载的 AIC8800D80 蓝牙芯片 ROM 有 bug——手柄进入经典蓝牙 Sniff 省电模式后再关机断连，芯片会直接死机锁死串口流控。解决办法是在 `hci0` 起来后禁用 `SNIFF`，BSP 已经自动配好了。

- **平台**：Radxa Zero 3W（AIC8800D80，Wi-Fi 走 SDIO，蓝牙走 `/dev/ttyS1`）
- **手柄**：飞智黑武士 5 Pro（蓝牙档，识别为 `Xbox Wireless Controller`）
- **系统**：Debian 12 Bookworm，BlueZ 5.66

## 故障现象

1. 开机后第一次连手柄很正常，只要不关手柄就能一直稳用。
2. 只要把手柄关机再开机，就再也连不上了。
3. 此时连板子本机查蓝牙都会直接超时：
   ```sh
   sudo hciconfig hci0 version
   # Can't read version info hci0: Connection timed out (110)
   ```
   内核日志 `journalctl -b -k` 会在手柄断连 2 秒后报 `Bluetooth: hci0: Opcode 0x0c1a failed: -110` 和 `tx timeout`。

## 怎么查出来的

1. **串口被芯片自己锁死了**：查 `/proc/tty/driver/serial` 发现，正常时 `/dev/ttyS1` 的流控引脚是 `RTS|CTS|DTR`，一出故障 `CTS` 就没了，说明是蓝牙芯片主动撤掉了允许发送信号，导致主机所有 HCI 指令全发不出去。
2. **排除了两个常见坑**：
   - `rfkill`：不能去手动 unblock `bt_default`，它会动到 UART1 流控引脚，反而导致蓝牙复位失败。
   - Wi-Fi 省电：关了 `aic8800_fdrv` 的 `ps_on` 一样 100% 复现。
3. **`btmon` 抓到实锤**：手柄连上约 1 秒就会进 7.5ms 的 `Sniff` 省电模式。关机时，芯片退出 Sniff 切回 `Active`，几十微秒后紧跟 `Disconnect Complete`，不到 1 毫秒芯片就吐出一个固件断言事件（`Vendor 0xff: 57 ... b3 0a 0a 00`），从此彻底失联。
4. **升最新官方固件也没用**：把 Radxa 官方源的 `aic8800-firmware` 和 `aic8800-sdio-dkms` 升到最新 `5.0+git20260123` 后，照样在完全一样的位置死机。确认是芯片 ROM 里的固有 bug。

## 怎么修的

Linux 每次拉起 `hci0` 时，默认链路策略是 `RSWITCH SNIFF`。只要把 `SNIFF` 关掉（只留 `RSWITCH`），让链路全程待在 Active 模式，就不会触发这个死机路径。

注意有个小坑：每次 `bluetooth.service` 启动或重启，内核都会把策略重置回 `RSWITCH SNIFF`，所以必须在 `bluetooth.service` 起来**之后**再关一次。

现在 `microduck-bsp-zero3w` 已经内置了永久修复，不用手动操作：

- 脚本 [aic8800-disable-sniff](../bsp/zero3w/scripts/aic8800-disable-sniff)：等 `hci0` 就绪后跑 `hciconfig hci0 lp rswitch`，如果开机瞬间已经有手柄抢先连上，顺手把它也踢出 Sniff。
- 服务 [aic8800-bt-nosniff.service](../bsp/zero3w/systemd/aic8800-bt-nosniff.service)：绑定在 `bluetooth.service` 之后，开机或手动重启蓝牙服务都会自动生效。

修复后实测连续开关手柄、重启蓝牙、整板冷热重启都没再出现过超时，手柄开机不到 1 秒就能回连上线。

## 怎么确认正常

```sh
# 三个服务都应该是 active
systemctl is-active bluetooth.service aic8800-bt-nosniff.service microduck-gamepad.service

# Link policy 里应该只有 RSWITCH，不能出现 SNIFF
sudo hciconfig hci0 -a | grep -E 'UP RUNNING|Link policy'

# ttyS1 应该显示 RTS|CTS|DTR
sudo cat /proc/tty/driver/serial

# 看手柄当前状态
gamepadctl raw-status
```
