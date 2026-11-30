# Zero 3W（AIC8800）蓝牙手柄断连后卡死排查与解决记录

- **日期**：2026-11-22
- **硬件平台**：Radxa Zero 3W（板载 AIC8800D80 SDIO Wi-Fi + UART `/dev/ttyS1` 蓝牙）
- **外设**：飞智黑武士 5 Pro（原生蓝牙档，枚举为 `Xbox Wireless Controller`，MAC `15:70:E7:46:45:5C`，VID/PID `045E:02E0`）
- **系统环境**：Debian 12（Bookworm），内核 `6.1.84-10-rk2410-nocsf`，BlueZ `5.66`

---

## 一、故障现象

1. 板子开机后，**第一次**连接手柄很快（约 2～3 秒即可 `online=1`），且只要保持连接，一直稳定可用。
2. 一旦**把蓝牙手柄关机再重新开机**，第二次回连就会卡住（手柄黄灯慢闪十几秒甚至彻底连不上），`gamepadd` 日志报 D-Bus 超时（`org.freedesktop.DBus.Error.NoReply`）或 `br-connection-busy`。
3. 此时不仅手柄连不上，板子本机执行 `sudo hciconfig hci0 version` 也会直接超时：
   ```text
   Can't read version info hci0: Connection timed out (110)
   ```

---

## 二、排查过程（按先后顺序）

### 1. 排除配对与上层应用问题，锁定内核 HCI 超时
查看历次开机的 `journalctl -b -k` 发现固定规律：**每次手柄关机断连后正好 2 秒**，内核就连续报错：
```text
Bluetooth: hci0: Opcode 0x0c1a failed: -110
Bluetooth: hci0: command 0x0c1a tx timeout
Bluetooth: hci0: Opcode 0x0408 failed: -110
```
- `0x0c1a` 是 `HCI_Write_Scan_Enable`（手柄断开后，Linux 通知蓝牙芯片重新开启 Page Scan 以便下次连接）。
- `-110`（`ETIMEDOUT`）说明蓝牙芯片对主机发出的 HCI 指令完全无应答。

### 2. 检查串口层与流控状态
- 尝试停止 `rsetup-hciattach@ttyS1.service` 时，`hciattach` 进程卡死。通过 `ps -eo pid,stat,wchan,args` 看到其阻塞在内核函数 **`tty_wait_until_sent`**。
- 对比 `/proc/tty/driver/serial` 中 `/dev/ttyS1`（`mmio:0xFE650000`）的硬件流控引脚状态：
  - 正常时：`RTS|CTS|DTR`
  - 故障后：`RTS|DTR`（**`CTS` 信号消失**）
- 说明 **AIC8800 蓝牙侧主动撤掉了流控允许信号（主机侧 CTS 失活）**，导致主板 UART1（启用了 `1500000 flow` 硬件流控）无法再发送任何字节，所有 HCI 指令全部积压超时。

### 3. 逐项排除常见诱因
- **排除 `rfkill` 软禁干扰**：测试 `rfkill unblock 0`（`bt_default`）后，`bt_rfkill` 会切换 `gpio-77`（`UART1_RTSN`）的引脚复用，反而导致 `aic8800-reset` 失败，因此不能解除 `bt_default` 软禁，保持原状。
- **排除 Wi-Fi 省电联动（`ps_on`）**：测试写入 `options aic8800_fdrv ps_on=0` 重启后，确认 `/sys/module/aic8800_fdrv/parameters/ps_on` 为 `N`，但手柄断连后依然 100% 复现超时，故排除并删除了该临时配置。

### 4. `btmon` 实时抓包定位到芯片固件断言崩溃
挂起 `sudo btmon -t -i hci0` 完整录制“连接 → 关机断连 → 超时”的全过程，抓到了决定性证据：
```text
> HCI Event: Mode Change (0x14) plen 6        22:10:57.179394
        Mode: Sniff (0x02)
        Interval: 7.500 msec (0x000c)
...
> HCI Event: Mode Change (0x14) plen 6        22:11:05.469974
        Mode: Active (0x00)
> HCI Event: Disconnect Complete (0x05)       22:11:05.470002   # 仅 28 us 后
        Reason: Remote User Terminated Connection (0x13)
> HCI Event: Vendor (0xff) plen 13            22:11:05.470848   # 仅 846 us 后
        57 00 00 00 00 00 00 00 00 b3 0a 0a 00
< HCI Command: Write Scan Enable (0x03|0x001a) 22:11:05.634841  # 从此芯片再无任何应答
```

### 5. 升级官方驱动与固件验证
将 Radxa 官方源的 `aic8800-firmware`、`aic8800-sdio-dkms`、`aicrf-test` 从 `4.0+git20241119.06da8476-1`（蓝牙补丁 `Nov 18 2024 - git 1a301b6`）升级到最新 `5.0+git20260123.5f7be68d-11`（蓝牙补丁 `Aug 01 2025 - git a26f071`）并重启复测：
- 断连瞬间**依然**在同一位置抛出完全相同地址的厂商断言事件 `57 00 00 00 00 00 00 00 00 b3 0a 0a 00` 并锁死 CTS。
- 由此确认：**这是 AIC8800D80 芯片 ROM 层的固有缺陷**——当经典蓝牙（BR/EDR）链路处于 **Sniff 模式**，在远端手柄关机触发 `Sniff → Active` 退出后紧跟 `Disconnect Complete`（间隔仅几十微秒）时，芯片内部触发固件 Assert 死机。

---

## 三、根本原因与解决思路

- **根因**：Linux 蓝牙协议栈在 `hci0` 每次启动时，默认下发的链路策略是 `Link policy: RSWITCH SNIFF`，允许远端设备协商进入 Sniff 节能模式。黑武士 5 Pro 连上约 1 秒后就会进入 `7.5 ms` Sniff 模式，关机时退出 Sniff 并瞬间断链，精准踩中 AIC8800D80 的 ROM 断言 Bug，导致芯片死机。
- **解法**：**禁用 `hci0` 的 BR/EDR `SNIFF` 链路策略**，只保留 `RSWITCH`（`hciconfig hci0 lp rswitch`）。链路全程工作在 Active 模式，手柄断连时不会发生 `Sniff → Active → Disconnect` 竞态，彻底绕过该 ROM 崩溃点。

### 关键细节（持久化避坑）
实测发现，每次 `bluetooth.service` 启动或重启拉起 `hci0` 时，内核 `hci_dev_open_sync()` 会把 `Link policy` **重新重置回 `RSWITCH SNIFF`**。  
因此不能把 `hciconfig hci0 lp rswitch` 放在 `bluetooth.service` 启动之前，必须绑定在 `bluetooth.service` 启动**之后**自动执行，同时顺手清理开机窗口内可能已经提前连上的活跃连接。

---

## 四、永久化配置方案

本目录已新增两个文件并同步部署到 Zero 3W：

1. **[aic8800-disable-sniff](../bsp/zero3w/scripts/aic8800-disable-sniff)**（安装至 `/usr/libexec/microduck/bsp/aic8800-disable-sniff`）
   - 等待 `hci0` 进入 `UP RUNNING`；
   - 执行 `/usr/bin/hciconfig hci0 lp rswitch` 禁用后续所有新连接的 `SNIFF`；
   - 扫描当前已建立的 ACL 连接，若开机瞬间手柄已抢先连上，立即执行 `hcitool lp <MAC> rswitch` 并发送 `Exit Sniff Mode`（`hcitool cmd 0x02 0x0004 <handle_lo> <handle_hi>`）。

2. **[aic8800-bt-nosniff.service](../bsp/zero3w/systemd/aic8800-bt-nosniff.service)**（安装至 `/lib/systemd/system/aic8800-bt-nosniff.service`）
   - 通过 `WantedBy=bluetooth.service`、`BindsTo=bluetooth.service`、`After=bluetooth.service rsetup-hciattach@ttyS1.service` 绑定到蓝牙服务生命周期；
   - 无论**整板冷/热重启**还是**手动 `systemctl restart bluetooth`**，都会自动重新下发 `lp rswitch`。

### 后续重装系统时的部署命令
安装 `microduck-bsp-zero3w`。手柄配对步骤见 [手柄说明](../daemons/gamepad/README.md)。

---

## 五、实测验证结果

1. **连续开关手柄测试（禁用 Sniff 后）**：
   - 连续 2 次“长按 Logo 关机 → 短按 Logo 重开”，`btmon` 确认 **0 次进入 Sniff、0 次 `Vendor (0xff)` 崩溃、0 次 `0x0c1a tx timeout`**；
   - `Write Scan Enable (0x0c1a)` 立即返回成功，手柄开机后约 **0.28 秒完成蓝牙建链、0.6 秒 `gamepadd` 上线 `online=1`**，串口全程保持 `RTS|CTS|DTR`。
2. **`systemctl restart bluetooth.service` 持久性测试**：
   - 重启蓝牙服务后，`aic8800-bt-nosniff.service` 自动触发，`hciconfig hci0 -a` 显示 `Link policy: RSWITCH`（无 `SNIFF`）。
3. **整板重启（冷/热启动）验证**：
   - 整板重启后 5 项服务（`rsetup-aic8800-reset@ttyS1`、`rsetup-hciattach@ttyS1`、`bluetooth`、`aic8800-bt-nosniff`、`gamepad`）全部 `active`；
   - `aic8800-bt-nosniff.service` 在开机第 12.92 秒（`microduck-gamepad.service` 启动之前）自动执行完成；
   - `hciconfig hci0 -a` 为 `UP RUNNING PSCAN` / `Link policy: RSWITCH`（无 `SNIFF`），`/proc/tty/driver/serial` 为 `RTS|CTS|DTR`，内核 0 条 HCI 超时报错。
4. **常用状态检查命令**：
   ```bash
   systemctl is-active bluetooth.service aic8800-bt-nosniff.service microduck-gamepad.service
   sudo hciconfig hci0 -a | grep -E 'UP RUNNING|Link policy'
   sudo cat /proc/tty/driver/serial
   gamepadctl raw-status
   ```
