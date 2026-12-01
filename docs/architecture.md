# Zero 3W 软件架构

## 进程与 IPC

公共 C++17 头位于 `libs/*/include/microduck`。应用包含 `microduck/ipc/paths.hpp`，摄像头的 memfd 布局和帧标志定义在同目录的 `cam_ipc.hpp`。CMake 从路径头生成两个 Python 客户端的 socket 地址。每个守护进程都由独立 systemd unit 启动。

| 服务 | 数据来源与职责 | /run/microduck/ 下的接口 |
| --- | --- | --- |
| microduck-cam | IMX219、RKISP、MPP；按需采集、热配置与编码 | cam/state.sock、control.sock、stream.sock |
| microduck-imu | AT32 串口配置、校准与原始遥测 | imu/state.sock、state-1khz.sock、control.sock |
| microduck-gamepad | BlueZ、evdev 与 hidraw；按配置 MAC 获取输入和控制振动 | gamepad/state.sock、state-1khz.sock、control.sock |
| microduck-voice | 麦克风、KWS、ASR、A/B 识别、音频反馈与配置保存 | voice/fridayd.sock，NDJSON 流 |
| microduck-view | libevent 提供网页、SSE、摄像头 MSE/WebRTC 与控制桥接 | 连接以上服务，监听 TCP 8080 |

状态和高速遥测沿用 Unix SEQPACKET，摄像头、手柄和 IMU 控制沿用 DGRAM。摄像头以 SCM_RIGHTS 传递 memfd。网页静态文件从 `/usr/share/microduck/view/static` 读取。协议、采样频率和实物记录保存在各模块 README。

## 配置与权限

五个服务统一以 microduck:microduck 运行，systemd 创建各自的运行目录（0750），UMask 为 0007。BSP 创建系统用户，加入板上存在的硬件组，并将已有 radxa 用户加入 microduck 组。新组权限在下次登录生效。摄像头和语音的参数保存以同目录临时文件原子替换对应 conffile。配置目录使用 sticky bit，并给服务账户写 ACL，普通组成员只有读取和遍历权限。

| 文件 | 用途 |
| --- | --- |
| /etc/microduck/cam.conf | 默认采集、码率、GOP 和翻转参数 |
| /etc/microduck/gamepad.conf | 一行 address=蓝牙地址，重启服务生效 |
| /etc/microduck/voice.conf | 原有扁平 JSON，默认英文 INT8 唤醒与豆包 2.0 复核 |
| /etc/microduck/secrets.env | 管理员提供、root:root 0600，由 microduck-voice.service 读取 |
| /usr/share/microduck/models/voice | 英文、双语 Zipformer 和 TCN 唤醒资源 |
| /usr/share/microduck/models/asr | Silero VAD 和所选本地识别引擎的 profile 子目录 |

BSP 将三个自定义 DTBO 安装到 /boot/dtbo。首次安装启用五个官方 overlay，设置串口、蓝牙服务及默认启动目标。升级继续刷新 U-Boot 配置，保留管理员对 overlay、串口和默认 target 的选择。

## 包的边界

| 二进制包 | 主要内容 |
| --- | --- |
| microduck-bsp-zero3w | DTBO、Radxa 服务 drop-in、硬件脚本、udev 和系统用户 |
| libmicroduck0 | S288、AT32 IMU、音频、豆包和通用 ASR 的版本化共享库 |
| libmicroduck-dev | 公共头、链接器名称与 MicroDuck CMake package |
| microduck-tools | s288ctl、at32-imuctl、micctl、speakerctl、doubao-asrctl、asrctl |
| microduck-cam、microduck-imu、microduck-gamepad、microduck-voice、microduck-view | 各自的守护进程、unit 和所需资源；camctl、gamepadctl、fridayctl 随所属服务安装 |
| microduck-zero3w-full | BSP、运行库、工具和全部应用的元包 |

Sherpa-ONNX、ONNX Runtime、匹配头文件、模型权重通过三个独立包提供。公有库位于 Debian multiarch 库目录，供应商运行库位于该目录的 microduck/ 子目录。安装的可执行文件使用目标架构对应的 RPATH。

## 外部构建输入

| 锁文件 | 固定的输入 | 校验依据 |
| --- | --- | --- |
| [image/base.lock](../image/base.lock) | Radxa rsdk-b1 官方 KDE 基础镜像资产 | 下载 URL 与 SHA-512 |
| [image/rsdk/rsdk.lock](../image/rsdk/rsdk.lock) | CLI 镜像使用的 rsdk 源码 | 仓库、commit 及该提交记录的子模块 |
| [packaging/speech-runtime/runtime.lock](../packaging/speech-runtime/runtime.lock) | Sherpa-ONNX 2.0.3 RKNN 与 ONNX Runtime 1.28.2 | 包版本、下载 URL、归档及库和头文件的 SHA-256 |
| [packaging/voice-models/manifest.json](../packaging/voice-models/manifest.json) | 唤醒模型、VAD 和仓库内的唤醒词 | 包版本、上游 URL、归档及每个安装文件的 SHA-256 |

## Bookworm arm64 构建准备

1. 在 Debian Bookworm arm64 构建机配置 Debian 和 Radxa 软件源，安装 curl、python3、dpkg-dev、binutils、patchelf 和 rknpu2-rk356x。
2. 运行以下两个脚本下载并校验锁定输入，在同一输出目录生成 runtime、runtime-dev 和 models。模型包包含 KWS、Silero VAD 和三个自定义唤醒词文本；使用本地 ASR profile 时另行配置其声学模型和 tokens.txt。
3. 安装 runtime 和 runtime-dev 及主包构建依赖，再构建十个主包。部署时将主包、runtime 和 models 放入同一 APT 源。

```sh
packaging/speech-runtime/build-deb.sh /srv/microduck/debs
packaging/voice-models/build-deb.sh /srv/microduck/debs
sudo apt install /srv/microduck/debs/microduck-speech-runtime*.deb
sudo apt build-dep .
dpkg-buildpackage -us -uc -b
```

独立源码构建示例：

```sh
cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr -DMICRODUCK_BUILD_LOCAL_ASR=ON
cmake --build build
DESTDIR="$PWD/build/stage" cmake --install build
```

MICRODUCK_BUILD_BSP、CAM、IMU、GAMEPAD、VOICE、VIEW、TOOLS 使用相同的 MICRODUCK_BUILD_ 前缀，默认开启。开启 VOICE 或 LOCAL_ASR 都会构建 microduck_asr 和开发头，TOOLS 控制 asrctl。fridayd 直接链接 microduck_asr。VOICE 和 LOCAL_ASR 均关闭可省去语音 SDK 依赖。语音构建默认使用 pkg-config，也可指定 MICRODUCK_SPEECH_RUNTIME_DIR。

## APT 包源

GitHub Pages 提供签名的 Bookworm arm64 软件源。板端将源公钥 `microduck.gpg` 保存到 `/etc/apt/keyrings/microduck.gpg`，在 `/etc/apt/sources.list.d/microduck.list` 写入下面一行。完整安装命令见 [README](../README.md)。

```text
deb [signed-by=/etc/apt/keyrings/microduck.gpg] https://zhangstudylife.github.io/microduck-zero3w/ ./
```

发布前，在仓库设置中将 Pages 的 Source 设为 GitHub Actions，并将可非交互签名的 ASCII 格式私钥存入 `APT_GPG_PRIVATE_KEY` Secret。`prepare-apt` 从包构建产物生成 `Packages`、`Packages.gz` 和 `Release`（Origin 和 Label 均为 `MicroDuck`）。它在临时 GnuPG 目录中导入私钥，对 `Release` 签名生成 `InRelease` 和 `Release.gpg`，将公钥、索引、签名和软件包一起归档。`publish-apt` 使用准备作业传入的产物名称部署到 Pages。单独重跑发布作业时会复用同一份归档。

本地使用时，将 `.deb` 放在同一目录，在装有 `apt-utils` 的主机运行 `packaging/apt-repo/build-repo.sh /srv/microduck/debs`。本机的源条目为 `deb [trusted=yes] file:/srv/microduck/debs ./`。增删包后重新生成索引。

## 镜像与 CI

- 路线 B 在具备 systemd-nspawn、guestfish、gdisk、parted、xz、dpkg-scanpackages 和网络访问的 Linux arm64 主机上执行 `sudo image/build-from-official-rootfs.sh DEBS_DIR OUTPUT_DIR`。准备容纳 rootfs、未压缩 tar 和磁盘镜像的临时空间。脚本按 base.lock 下载、校验两个实际输入，在独立 rootfs 中安装元包，使用官方分区和 bootloader 配方生成压缩镜像。此路线保留 KDE 软件包，默认进入 multi-user.target。
- 路线 C 在配置好的 rsdk 开发环境执行 `image/rsdk/build.sh DEBS_DIR OUTPUT_DIR`，按 rsdk.lock 浅检出源码并初始化子模块，从 bookworm cli 生成无桌面镜像。两条路线均使用当前可用的 Debian/Radxa 依赖仓。
- 推送到 `main`、向 `main` 发起 PR、推送 `v*` 标签或手动运行 `build-debs.yml` 都会构建软件包。`packages` 在 GitHub 托管的 `ubuntu-24.04-arm` 上使用 `debian:bookworm` 容器原生构建。容器校验 Radxa keyring 包的 SHA-256 后启用 `bookworm` 和 `rk3566-bookworm` 两个签名源，分别获取 RKNN 和 MPP 依赖。十个主包和三个按锁文件构建的语音包一并上传为 `microduck-bookworm-debs`。
- PR 生成带 ~pr 后缀的候选包，手动构建只上传产物。CI 在原生 ARM64 上跑带 ASan/UBSan 的 CTest 和 Lintian，并在锁定的 Radxa Bookworm 根文件系统中真实安装、降级、再升级。正式标签须与 debian/changelog 版本匹配，且属于 main 历史。通过后发布签名 APT 索引，保留本版及上一版，并在 GitHub Release 归档当前包与 SHA256SUMS。
- 镜像工作流 `build-image.yml` 仍由手动触发，使用自托管的 `microduck-image` ARM64 runner，从指定包构建 run 下载同名产物并制镜。该主机需具备相应的非交互 sudo 权限，路线 C 还需预装 rsdk 构建工具。
- 板端验收顺序为安装元包、重启、核对八个 overlay 与串口、检查五个 unit，再测试手柄输入/振动、IMU 高速流、摄像头推流/保存、语音唤醒和 ASR 切换、网页资源与控制接口。配置密钥和实际识别模型后验证云端及本地识别。

[Radxa rsdk-b1 发行页](https://github.com/radxa-build/radxa-zero3/releases/tag/rsdk-b1) · [rsdk 构建说明](https://radxaos-sdk.github.io/rsdk/cmd/rsdk-build.html)
