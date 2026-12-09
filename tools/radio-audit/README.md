# Wi-Fi 与蓝牙重启稳定性测试工具

这套脚本用于在 Windows 电脑上给 Zero 3W 做**反复软件重启压测**，自动通过 SSH 和 USB 调试串口（115200）检查每一轮重启后 Wi-Fi、SSH、蓝牙和手柄是否都能正常拉起来。

## 脚本怎么用

```powershell
# 1. 跑重启压测（采集日志到指定输出目录）
python tools/radio-audit/run.py `
  --host 10.29.0.9 `
  --ssh-helper <SSH脚本路径> `
  --serial-helper <串口脚本路径> `
  --port COM15 `
  --count 50 `
  --output <输出目录>

# 2. 根据采集结果生成中文报告（验收结果.md）和逐轮表格（boot-results.csv）
python tools/radio-audit/summarize.py <输出目录>
```

主要参数：`--count` 重启轮数（默认 50）、`--interval` 轮间等待秒数（默认 340）、`--boot-timeout` 开机超时秒数（默认 150）、`--soak` 最后一轮持续监测秒数（默认 1800）。

每轮脚本都会核对新 `boot_id`，检查 `wlan0` 联网与 SSH 登录、读一次蓝牙 HCI 版本确认 AIC8800 没卡死、以及手柄绑定和在线状态；如果 SSH 失联则改走串口抓取现场。

## 2026-11-20 夜间实测记录

- **计划**：从 02:48 起做 50 轮软件重启（因现场无法远程断电，冷启动次数为 0）。
- **结果**：
  - **前 38 轮全部通过**：每次都能连回 5 GHz Wi-Fi（内核启动后约 16–18 秒连上并拿到 DHCP IP），SSH 正常登录，蓝牙 HCI 应答正常，手柄绑定没丢；轮间 570 次 SSH 探测全通。
  - **第 39 轮失联（06:23）**：发出重启请求后串口只留下关机日志，之后既没有开机输出也连不上网，现场无法断电导致测试中止。
- **后续改进**：新版 `run.py` 改为在发重启指令前就开始全程录制原始串口字节，方便下次真遇到卡死时定位到底停在关机、U-Boot 还是内核阶段。

## 排查备忘

- **无线模组**：Zero 3W 板载 AIC8800，Wi-Fi 走 SDIO（`aicwf_sdio`），蓝牙走 `/dev/ttyS1`（1500000 波特率 + 硬件流控），开机等 `wlan0` 注册并确认蓝牙复位应答后再拉 `hciattach`。
- **看上一次重启的日志**（板子已开启持久化 journal）：
  ```sh
  journalctl --list-boots
  journalctl -b -1 -k
  journalctl -b -1 -u NetworkManager -u wpa_supplicant -u rsetup-aic8800-reset@ttyS1
  ```
- 如果遇到的是“手柄断连后蓝牙卡死”，见 [AIC8800 蓝牙排查记录](../../docs/bluetooth-aic8800-notes.md)。
