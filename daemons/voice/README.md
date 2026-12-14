# 语音服务（`microduck-voice` / `friday`）

运行在 Zero 3W 上的语音守护进程 `fridayd`（配客户端 `fridayctl`），负责两件事：

1. **本地低功耗语音唤醒**：常驻监听麦克风，没叫醒不联网不花钱。
2. **唤醒后语音识别**：默认使用豆包流式 ASR，配置云端凭据后即可识别。`microduck-asr-default` 提供轻量中英双语离线模型 `cpu-zipformer-small`，可在网页中手动选择，启用后支持断网识别。

## 配置与启动

装完软件后 `microduck-voice.service` 默认开机自启。deb 随包安装的 `/etc/microduck/voice.conf` 启用 `sherpa-zhen-c16-int8` 中英双语唤醒，默认关闭离线 ASR，主识别引擎为 `doubao-2.0`。

`vad_enabled` 默认打开。检测到起音后，KWS 默认回溯 `vad_preroll_ms=400`，并在末次语音后等 `vad_hangover_ms=1500` 再进入休眠。KWS 和 ASR 均用一个推理线程。A/B 测试可对同一批 WAV 分别运行 `fridayd bench ENGINE --vad 0 WAV...` 和 `fridayd bench ENGINE --vad 1 WAV...`，需要读取自定义 VAD 参数时加 `--config /etc/microduck/voice.conf`。

- **配置豆包云端密钥**：参考 `/etc/microduck/secrets.env.example` 创建 `/etc/microduck/secrets.env`（属主 `root:root`，权限 `0600`），写入 `DOUBAO_API_KEY=...`，改完重启服务：
  ```sh
  sudo systemctl restart microduck-voice
  ```
- **安装更多离线识别模型（可选）**：运行 `microduck-asr-model` 查看可选列表，按需执行 `sudo microduck-asr-model <模型名>`（默认优先从国内 `hf-mirror.com` 单文件直拉，支持 `--mirror`、`--url`、`--from` 及 `/etc/microduck/asr-mirrors.conf` 覆盖镜像），之后可以在网页调试台的“语音”页直接切换。

## 常用命令（`fridayctl`）

```sh
fridayctl vad                        # 实时查看声音检测与唤醒词处理，Ctrl+C 退出
fridayctl watch                      # 实时看状态切换、连接耗时和识别字幕（NDJSON）
fridayctl status                     # 看当前状态、唤醒计数和内存占用
fridayctl wake                       # 手动触发一次唤醒进入识别
fridayctl stop                       # 立刻结束本次识别，回到待机
fridayctl quit                       # 让 fridayd 正常退出
journalctl -u microduck-voice -f     # 实时看服务日志
```

### 排查 VAD 误触和漏检

运行 `fridayctl vad`，先保持安静，再正常说话，停下后等约 1.5 秒。正常顺序是休眠、检测到声音、延迟休眠、休眠。安静时触发次数持续增加，说明环境声也通过了门控。说话时一直休眠，说明当前声音没通过门控。进入检测状态不代表识别到了唤醒词。

终端约每 120 ms 刷新一次，同一状态原行刷新。音量和底噪是 VAD 高通滤波后的 RMS，单位 dBFS，显示下限 −120。信噪比为两者的线性幅值比。KWS 处理中表示上次刷新以来有音频送入唤醒词模型并完成处理。暂停检测表示语音会话、静音或模型切换暂时停止门控。已关闭表示配置禁用了 VAD，唤醒词仍可工作。

`fridayctl status` 和 `fridayctl watch` 的遥测提供 `vad_state`、`vad_dbfs`、`vad_noise_dbfs`、`vad_ratio`、`vad_remaining_ms`、`vad_triggers`、`kws_frames`。触发次数与 KWS 帧数从服务启动累计。短暂的确认状态可能落在两次刷新之间。未采到有效音频、暂停或旁路时音量、底噪与幅值比均为 null。

## 三套实测好用的唤醒方案

如果想在终端前台试不同参数对比效果，先 `sudo systemctl stop microduck-voice`，再用有麦克风权限的账号跑下面命令（加 `--config /dev/null` 跳过配置文件；前台运行时密钥从当前环境变量读）：

**1. 英文主力（推荐，`Hey, Friday`）**——最稳、0 误触，内存约 55 MB，单核 CPU 约 23%：

```sh
# 省钱直通模式（本地已 0 误触，300ms 预卷）
/usr/libexec/microduck/fridayd live sherpa-en-int8 --agc 1 --gain 16 --thresh 0.25 --boost 1.5 --threads 1 --verify 0 --hot 6000 --config /dev/null

# 嘈杂环境双保险（开云端二次确认 + 2000ms 预卷）
/usr/libexec/microduck/fridayd live sherpa-en-int8 --agc 1 --gain 16 --thresh 0.25 --boost 1.5 --threads 1 --verify 1 --preroll 2000 --hot 6000 --config /dev/null
```

**2. 中英双语（`Hey, Friday` + `天猫精灵`）**——内存约 55 MB，单核 CPU 约 23%：

```sh
/usr/libexec/microduck/fridayd live sherpa-zhen-c16-int8 --agc 1 --gain 16 --thresh 0.20 --boost 1.5 --threads 1 --verify 0 --hot 6000 --config /dev/null
```

**3. 极省内存（`tcn-friday`）**——内存仅约 29 MB，触发最快，但容易误触，必须开 `--verify 1` 靠云端静默拦截：

```sh
/usr/libexec/microduck/fridayd live tcn-friday --agc 0 --gain 16 --thresh 0.80 --cons 3 --threads 1 --verify 1 --preroll 1600 --hot 6000 --config /dev/null
```

> 详细的模型横评、参数调优和实测数据见 [板端评测记录](BENCHMARK_REPORT.md)。构建说明见 [架构与构建文档](../../docs/architecture.md)。

## 自定义唤醒词

不用重新训练模型，直接改词表文件然后重启 `microduck-voice` 即可：

- **英文模型**：改 `/usr/share/microduck/models/voice/sherpa_en/keywords.txt`（按同目录 `tokens.txt` 里的 BPE 单元拼）。
- **双语模型**：改 `/usr/share/microduck/models/voice/sherpa_zhen/keywords.txt`（英文写 ARPAbet 音素，中文写带声调拼音，例如 `t iān m āo j īng l íng @天猫精灵`）。
