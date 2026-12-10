# 语音服务（`microduck-voice` / `friday`）

运行在 Zero 3W 上的语音守护进程 `fridayd`（配客户端 `fridayctl`），负责两件事：

1. **本地低功耗语音唤醒**：常驻监听麦克风，没叫醒不联网不花钱。
2. **唤醒后语音识别**：默认使用豆包流式 ASR，配置云端凭据后即可识别。`microduck-asr-default` 提供轻量中英双语离线模型 `cpu-zipformer-small`，可在网页中手动选择，启用后支持断网识别。

## 配置与启动

装完软件后 `microduck-voice.service` 默认开机自启。deb 随包安装的 `/etc/microduck/voice.conf` 启用 `sherpa-zhen-c16-int8` 中英双语唤醒，默认关闭离线 ASR，主识别引擎为 `doubao-2.0`。

- **配置豆包云端密钥**：参考 `/etc/microduck/secrets.env.example` 创建 `/etc/microduck/secrets.env`（属主 `root:root`，权限 `0600`），写入 `DOUBAO_API_KEY=...`，改完重启服务：
  ```sh
  sudo systemctl restart microduck-voice
  ```
- **安装更多离线识别模型（可选）**：运行 `microduck-asr-model` 查看可选列表，按需执行 `sudo microduck-asr-model <模型名>`（默认优先从国内 `hf-mirror.com` 单文件直拉，支持 `--mirror`、`--url`、`--from` 及 `/etc/microduck/asr-mirrors.conf` 覆盖镜像），之后可以在网页调试台的“语音”页直接切换。

## 常用命令（`fridayctl`）

```sh
fridayctl watch                      # 实时看状态切换、连接耗时和识别字幕（NDJSON）
fridayctl status                     # 看当前状态、唤醒计数和内存占用
fridayctl wake                       # 手动触发一次唤醒进入识别
fridayctl stop                       # 立刻结束本次识别，回到待机
fridayctl quit                       # 让 fridayd 正常退出
journalctl -u microduck-voice -f     # 实时看服务日志
```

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
