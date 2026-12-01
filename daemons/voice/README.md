# MicroDuck `friday` — 端侧低功耗语音唤醒 + 零丢字云端流式 ASR 网关

专为 **Radxa Zero 3W（RK3566 1 GB RAM + 单颗 DMM-4026 数字 MEMS 麦）** 设计的极简 C++17 语音网关守护进程（`fridayd`）与控制客户端（`fridayctl`）。

## 安装与运行

安装 microduck-voice、语音运行库和模型包后，systemd 以 microduck 身份运行 fridayd live。默认启动参数位于 /etc/microduck/voice.conf。管理员可在权限为 0600 的 /etc/microduck/secrets.env 中设置 DOUBAO_API_KEY。修改环境文件后重启 microduck-voice。

## 三套实测启动参数

下列命令用于前台比较。先停止服务，在有硬件权限的账户中运行，并用 --config /dev/null 显式跳过持久化参数。前台进程从自己的环境读取密钥。

### 方案 A（推荐主力：纯英文 `Hey, Friday` 总冠军）
实测 **30/30（100% 全难度含 -30 dB 轻声）+ 0 误触**，常驻内存 ~55 MB，单核 CPU ~23%：

```bash
# 极速省钱模式（本地 0 误触，300ms Pre-roll 连说不丢字）
/usr/libexec/microduck/fridayd live sherpa-en-int8 --agc 1 --gain 16 --thresh 0.25 --boost 1.5 --threads 1 --verify 0 --hot 6000 --config /dev/null

# 嘈杂客厅双保险模式（开启豆包云端二次校验 + 2000ms Pre-roll）
/usr/libexec/microduck/fridayd live sherpa-en-int8 --agc 1 --gain 16 --thresh 0.25 --boost 1.5 --threads 1 --verify 1 --preroll 2000 --hot 6000 --config /dev/null
```

### 方案 B（中英双语主力：同时支持 `Hey, Friday` + `天猫精灵`）
实测英文 **28/30 + 中文 `天猫精灵` 1/1 + 0 误触**，内存 ~55 MB，单核 CPU ~23%：

```bash
/usr/libexec/microduck/fridayd live sherpa-zhen-c16-int8 --agc 1 --gain 16 --thresh 0.20 --boost 1.5 --threads 1 --verify 0 --hot 6000 --config /dev/null
```

### 方案 C（极轻内存 + 极速触发：128 KB Causal TCN + 云端二次校验）
常驻内存仅 **~29 MB**，触发比 Zipformer 早 ~200 ms，需开启 `--verify 1` 靠豆包云端二审静默拦截误触：

```bash
/usr/libexec/microduck/fridayd live tcn-friday --agc 0 --gain 16 --thresh 0.80 --cons 3 --threads 1 --verify 1 --preroll 1600 --hot 6000 --config /dev/null
```

---

## 3. 另开终端实时监控与控制 (`fridayctl`)

```bash

fridayctl watch     # 实时订阅 NDJSON 事件流（含状态切换、connect_ms、ttft_ms、实时字幕）
fridayctl status    # 查询当前状态、唤醒/拦截计数与峰值内存
fridayctl wake      # 手动强制唤醒进入云端识别
fridayctl stop      # 立即挂断当前识别回 IDLE 省钱待机
fridayctl quit      # 优雅退出 fridayd
```

状态中的 primary_dropped_frames 和 secondary_dropped_frames 分别累计两路本地 ASR 因积压丢弃的 16 kHz 采样数。每路云端最多保留 15 秒尚未发完的音频，超限时终止该路会话。对比引擎中断时主识别继续。

---

## 4. 自定义修改唤醒词（零训练）

* 英文模型：编辑 `/usr/share/microduck/models/voice/sherpa_en/keywords.txt`（使用 `/usr/share/microduck/models/voice/sherpa_en/tokens.txt` 中的 BPE 单元）。
* 双语模型：编辑 `/usr/share/microduck/models/voice/sherpa_zhen/keywords.txt`（英文按 ARPAbet 音素、中文按带声调声母/韵母拼音，如 `t iān m āo j īng l íng @天猫精灵`）。

---

## 构建与服务日志

见 [主项目构建说明](../../docs/architecture.md)。使用 `journalctl -u microduck-voice -f` 查看运行日志。
