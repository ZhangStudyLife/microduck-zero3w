# Zero 3W 软件架构

## 进程与 IPC

公共 C++17 头位于 `libs/*/include/microduck`。应用包含 `microduck/ipc/paths.hpp`，摄像头的 memfd 布局和帧标志定义在同目录的 `cam_ipc.hpp`。CMake 从路径头生成 Python 工具使用的 socket 地址。六个守护进程各有独立的 systemd unit，前五个默认启动，舵机服务由管理员手动启用。

| 服务 | 数据来源与职责 | /run/microduck/ 下的接口 |
| --- | --- | --- |
| microduck-cam | IMX219、RKISP、MPP；按需采集、热配置与编码 | cam/state.sock、control.sock、stream.sock |
| microduck-imu | AT32 串口配置、校准与原始遥测 | imu/state.sock、state-1khz.sock、control.sock |
| microduck-gamepad | BlueZ、evdev 与 hidraw；按配置 MAC 获取输入和控制振动 | gamepad/state.sock、state-1khz.sock、control.sock |
| microduck-voice | 麦克风、KWS、ASR、A/B 识别、音频反馈与配置保存 | voice/fridayd.sock，NDJSON 流 |
| microduck-view | libevent 提供网页、SSE、摄像头 MSE/WebRTC 与控制桥接 | 连接以上服务，监听 TCP 8080 |
| microduck-control | 手动启用，S288 关节调度、标定与状态查询 | control/control.sock |

状态和高速遥测沿用 Unix SEQPACKET，摄像头、手柄和 IMU 控制沿用 DGRAM。摄像头以 SCM_RIGHTS 传递 memfd。网页静态文件从 `/usr/share/microduck/view/static` 读取。协议、采样频率和实物记录保存在各模块 README。

## 配置与权限

各服务以 microduck:microduck 运行，systemd 创建各自的运行目录（0750），UMask 为 0007。BSP 创建系统用户，加入板上存在的硬件组，并将已有 radxa 用户加入 microduck 组。新组权限在下次登录生效。摄像头和语音的参数保存以同目录临时文件原子替换对应 conffile。配置目录使用 sticky bit，并给服务账户写 ACL，普通组成员只有读取和遍历权限。

| 文件 | 用途 |
| --- | --- |
| /etc/microduck/cam.conf | 默认采集、码率、GOP 和翻转参数 |
| /etc/microduck/gamepad.conf | 一行 address=蓝牙地址，重启服务生效 |
| /etc/microduck/voice.conf | 原有扁平 JSON，默认英文 INT8 唤醒与豆包 2.0 复核 |
| /etc/microduck/secrets.env | 管理员提供、root:root 0600，由 microduck-voice.service 读取 |
| /var/lib/microduck/control/joints.conf | robotd 使用的每机关节标定，升级和重装保留 |
| /usr/share/microduck/models/voice | 英文、双语 Zipformer 和 TCN 唤醒资源 |
| /usr/share/microduck/models/asr | Silero VAD 和所选本地识别引擎的 profile 子目录 |

BSP 将三个自定义 DTBO 安装到 /boot/dtbo。首次安装启用五个官方 overlay，设置串口、蓝牙服务及默认启动目标。升级继续刷新 U-Boot 配置，保留管理员对 overlay、串口和默认 target 的选择。

## 包的边界

| 二进制包 | 主要内容 |
| --- | --- |
| microduck-bsp-zero3w | DTBO、Radxa 服务 drop-in、硬件脚本、udev 和系统用户 |
| libmicroduck0 | S288、AT32 IMU、音频、豆包和通用 ASR 的版本化共享库 |
| libmicroduck-dev | 公共头、链接器名称与 MicroDuck CMake package |
| microduck-tools | s288ctl、at32-imuctl、micctl、speakerctl、doubao-asrctl、asrctl、板端验收命令 microduck-selftest 和离线模型工具 microduck-asr-model |
| microduck-cam、microduck-imu、microduck-gamepad、microduck-voice、microduck-view | 各自的守护进程、unit 和所需资源；camctl、gamepadctl、fridayctl 随所属服务安装 |
| microduck-control | robotd、robotctl、手动启用的 unit 和关节模板 |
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
3. 安装 runtime 和 runtime-dev 及主包构建依赖，再构建十一个主包。部署时将主包、runtime 和 models 放入同一 APT 源。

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

`MICRODUCK_BUILD_*` 下的 BSP、CAM、IMU、GAMEPAD、VOICE、VIEW、CONTROL、TOOLS 开关默认开启。开启 VOICE 或 LOCAL_ASR 都会构建 microduck_asr 和开发头，TOOLS 控制 asrctl。fridayd 直接链接 microduck_asr。VOICE 和 LOCAL_ASR 均关闭可省去语音 SDK 依赖。语音构建默认使用 pkg-config，也可指定 MICRODUCK_SPEECH_RUNTIME_DIR。

## APT 包源

GitHub Pages 提供签名的 Bookworm arm64 软件源。板端将源公钥 `microduck.gpg` 保存到 `/etc/apt/keyrings/microduck.gpg`，在 `/etc/apt/sources.list.d/microduck.list` 写入下面一行。完整安装命令见 [README](../README.md)。

```text
deb [signed-by=/etc/apt/keyrings/microduck.gpg] https://zhangstudylife.github.io/microduck-zero3w/ ./
```

候选源与稳定源共用公钥。需要在板上试用候选版时，保留稳定源配置并执行以下命令。`-t testing` 会为本次安装选择候选版本及其依赖。候选源的签名索引带有 `NotAutomatic: yes`，默认升级继续选择稳定源。

```sh
echo 'deb [signed-by=/etc/apt/keyrings/microduck.gpg] https://zhangstudylife.github.io/microduck-zero3w/testing/ ./' | sudo tee /etc/apt/sources.list.d/microduck-testing.list
sudo apt update
apt-cache policy microduck-zero3w-full
sudo apt-get -t testing install microduck-zero3w-full
```

远程长期保留 `main` 和 `dev`。每个 PR 合并后，合并人必须删除该 PR 对应的远程临时开发分支。如果合并时没有自动删除，在已合并的 PR 页面点击 **Delete branch**。以 `dev` 为来源分支的 PR 合并后仍保留 `dev`。

候选与正式发布使用指向 `main` 已合并提交的标签。以 `0.1.3` 为例：

- `v0.1.3-rc.1` 为十个主包生成 Debian 版本 `0.1.3`，通过 ARM64 安装测试后上传到 `/testing/`。若需修订，再用 `v0.1.3-rc.2`，主包版本为 `0.1.3+build2`。这样已装首个候选的板子可以用 APT 升级；同一标签重跑会复用首次发布的包。三个语音包按各自锁文件的版本发布。
- 验收后，在同一提交推送正式标签 `v0.1.3`，工作流会自动在 `main` 上调度晋级。也可以手动运行 `gh workflow run build-debs.yml --ref main -f promote_tag=v0.1.3`。晋级从目标标签读取提交与版本，核对候选源签名及包的 SHA-256，将原包复制到稳定源并在 GitHub Release 归档相同的 `.deb` 与 `SHA256SUMS`。稳定源保留上一版供降级。
- 两个源通过同一份 Pages 归档部署。部署前核对线上签名索引的指纹，防止旧归档覆盖新发布。部署后从公网读取本次独有的 `meta/deploy-<run>-<attempt>.txt`，内容须与两个目标签名索引的 SHA-256 一致。正式晋级还须确认稳定源的新版元包返回 HTTP 200，全部通过才公开 GitHub Release 并标为 Latest。Pages 的 Source 设为 GitHub Actions，仓库环境使用 `APT_GPG_PRIVATE_KEY` 签名，验签公钥位于 `packaging/apt-repo/microduck.gpg`。

本地使用时，将 `.deb` 放在同一目录，在装有 `apt-utils` 的主机运行 `packaging/apt-repo/build-repo.sh /srv/microduck/debs`。本机的源条目为 `deb [trusted=yes] file:/srv/microduck/debs ./`。增删包后重新生成索引。

## 镜像与 CI

- 路线 B 在支持 loop 设备的 Linux arm64 主机上执行 `sudo image/build-from-official-rootfs.sh DEBS_DIR OUTPUT_DIR`。脚本按 base.lock 校验 Radxa 官方 b1 磁盘镜像的 SHA-512，将根分区扩大 1 GiB，在 systemd-nspawn 中安装元包，随后只读挂载成品、比对 Rockchip 引导区并压缩。所需软件包见制镜工作流。镜像保留官方 KDE 软件包，默认进入 multi-user.target。
- 路线 C 在配置好的 rsdk 开发环境执行 `image/rsdk/build.sh DEBS_DIR OUTPUT_DIR`，按 rsdk.lock 浅检出源码并初始化子模块，从 bookworm cli 生成无桌面镜像。两条路线均使用当前可用的 Debian/Radxa 依赖仓。
- `main`、PR、留空 `promote_tag` 的手动运行和候选标签触发 ARM64 构建。`packages` 在 GitHub 托管的 `ubuntu-24.04-arm` 上使用 `debian:bookworm` 容器。容器校验 Radxa keyring 包的 SHA-256，启用 `bookworm` 和 `rk3566-bookworm` 两个签名源获取 RKNN 和 MPP 依赖。
- PR 包带 `~pr` 后缀，手动构建只上传产物。CI 运行 clang-tidy、ASan/UBSan CTest、核心代码覆盖率和 Lintian。`install-test` 在锁定的 Radxa Bookworm 根文件系统中做安装、降级、升级和真实守护进程测试，使用临时签名源演练晋级，最后将验过的 Debian 包及源码提交上传为 `microduck-bookworm-debs`。
- 镜像工作流手动选择成功的包构建编号。例如 `gh workflow run build-image.yml -f package_run=编号 -f route=official-b1`。官方 Bookworm 路线使用 GitHub 托管 ARM64，复用该次构建的包和源码，检查成品磁盘的 GPT、启动 UUID、包版本及服务启用状态。产物包含 `.img.xz` 和 `SHA256SUMS`，镜像预置签名稳定源。rsdk CLI 路线使用已配置 rsdk 的自托管 `microduck-image` ARM64 runner。
- 板端安装元包并重启后运行 `microduck-selftest`。它检查五个自启服务和舵机 unit 的安装状态，舵机启用时还检查其运行状态和 socket。实机验收再测试手柄输入/振动、IMU 高速流、摄像头推流/保存、语音唤醒和 ASR 切换、网页资源与控制接口。

[Radxa rsdk-b1 发行页](https://github.com/radxa-build/radxa-zero3/releases/tag/rsdk-b1) · [rsdk 构建说明](https://radxaos-sdk.github.io/rsdk/cmd/rsdk-build.html)

## 新增模块开发规范

1. 在顶层 `CMakeLists.txt` 接入模块目录。可选守护进程沿用 `MICRODUCK_BUILD_*` 开关，例如 `MICRODUCK_BUILD_CONTROL` 控制 `robotd` 的构建。
2. 公共库使用 `microduck_library` 导出 `microduck::<名称>`，公共头放在 `include/microduck/`。
   版本化共享库归入 `libmicroduck0`，头文件、链接名和 CMake 导出目标归入 `libmicroduck-dev`。
3. 守护进程在 `debian/control` 声明分包、依赖和元包关系，用对应 `.install` 收集文件。
   unit 以 `microduck:microduck` 运行，设置 `NoNewPrivileges=yes`、`RuntimeDirectoryMode=0750` 和 `UMask=0007`。socket 路径统一放入 `ipc/paths.hpp`。
4. 在 `tests/CMakeLists.txt` 用 `add_test` 注册 CTest，新测试程序加入 `host-tests`。串流协议应覆盖合法帧、异常帧和重新同步。
5. 更新 `tools/ci/install-test.sh` 的包和 unit 清单，涉及 IPC 时补充已安装 daemon 的集成断言。
   在 `tools/board/selftest.py` 登记服务和 socket。自启服务始终必检，手动服务按 `microduck-control` 的约定检查安装状态，启用后检查进程和 socket，默认禁用时显示 `SKIP`。离线验收使用 `microduck-selftest --offline`。
