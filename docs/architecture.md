# 架构、打包与构建

这份文档说明整个仓库怎么拆分、文件装在板子哪儿、以及怎么自己编译、发版和做系统镜像。

## 服务怎么分工

六个后台服务各自独立运行，统一跑在 `microduck` 系统用户下，彼此通过 `/run/microduck/` 下的 Unix socket 通信（装好 BSP 后，现有的 `radxa` 用户会自动加入 `microduck` 组，重新登录就能直接跑各种 `*ctl` 工具）。

| 服务 | 干什么用 | Socket（位于 `/run/microduck/`） |
| --- | --- | --- |
| `microduck-cam` | IMX219 采集与 MPP 硬件编码 | `cam/state.sock`、`control.sock`、`stream.sock` |
| `microduck-imu` | 读取和配置 AT32 串口 IMU | `imu/state.sock`、`state-1khz.sock`、`control.sock` |
| `microduck-gamepad` | 读蓝牙手柄输入、发振动 | `gamepad/state.sock`、`state-1khz.sock`、`control.sock` |
| `microduck-voice` | 本地语音唤醒 + 云端/离线识别 | `voice/fridayd.sock` |
| `microduck-view` | 8080 端口网页调试台，汇总上面几个服务 | 监听 TCP `8080` |
| `microduck-control` | S288 舵机总线调度与关节控制（默认关闭） | `control/control.sock`（命令）、`control/state.sock`（25 Hz 关节和策略状态） |

公共 C++ 头文件都在 `libs/*/include/microduck/`，所有 socket 和配置路径统一定义在 `libs/ipc/include/microduck/ipc/paths.hpp`。

## 板子上的关键路径

| 路径 | 用途 |
| --- | --- |
| `/etc/microduck/cam.conf` | 摄像头默认参数 |
| `/etc/microduck/gamepad.conf` | 蓝牙手柄 MAC 地址（改完重启 `microduck-gamepad`） |
| `/etc/microduck/voice.conf` | 语音唤醒和识别配置 |
| `/etc/microduck/secrets.env` | 豆包 API 密钥，需手动创建（`root:root`，权限 `0600`） |
| `/var/lib/microduck/control/joints.conf` | 舵机关节标定数据（升级软件不会覆盖） |
| `/usr/share/microduck/control/policy/` | 软件包自带的 ONNX 模型与 manifest，供首次安装和回归测试使用 |
| `/var/lib/microduck/control/policy/` | 板端默认模型，tmpfiles 只复制缺少的文件 |
| `/var/lib/microduck/control/policies/` | 每个自定义模型占一个子目录，`active_model.txt` 保存所选名称 |
| `/var/lib/microduck/control/policy_logs/` | 策略每次运行的 CSV，属主 `microduck:microduck` |
| `/usr/share/microduck/models/voice/` | 默认自带的语音唤醒模型和唤醒词 |
| `/usr/share/microduck/models/asr/` | VAD 模型和按需下载的离线识别模型 |
| `/usr/share/microduck/view/static/` | 网页调试台静态资源 |

除了装服务之外，`microduck-bsp-zero3w` 还会顺手把板子环境配好：

- 启用所需的设备树 overlay（包括摄像头、NPU、串口、音频和 S288 SPI 发送）并配置串口。
- 开启 30 秒硬件看门狗，把 journal 日志改成重启保留（硬盘限 200 MiB，内存限 64 MiB）。
- 关闭 AIC8800 的 Wi-Fi 省电和蓝牙 Sniff 模式，避免断连卡死。

## Debian 分包

日常直接装整机元包 `microduck-zero3w-full` 即可。下面是实际拆分出的包：

| 包名 | 包含内容 |
| --- | --- |
| `microduck-bsp-zero3w` | 设备树 overlay、硬件脚本、udev、系统用户和基础配置 |
| `libmicroduck0` / `libmicroduck-dev` | S288、IMU、音频、语音的共享库和 C++ 开发头文件 |
| `microduck-tools` | 底层命令行工具、板端自检 `microduck-selftest`、离线模型安装器 `microduck-asr-model` |
| `microduck-cam` / `imu` / `gamepad` / `voice` / `view` / `control` | 对应的守护进程、systemd 服务和配套控制命令（`camctl`、`gamepadctl`、`fridayctl`、`robotctl`） |
| `microduck-speech-runtime` / `-dev` / `microduck-voice-models` | 单独打包的 Sherpa-ONNX、ONNX Runtime 运行库与基础语音模型 |
| `microduck-zero3w-full` | 一键安装上面全部内容的元包 |

## 自己编译与打包

在 Debian 12 Bookworm arm64 环境（配置好 Debian 和 Radxa 源，安装 `curl python3 dpkg-dev binutils patchelf rknpu2-rk356x`）下执行：

```sh
# 1. 先下载并打语音运行库和模型包
packaging/speech-runtime/build-deb.sh /srv/microduck/debs
packaging/voice-models/build-deb.sh /srv/microduck/debs

# 2. 装上语音运行库开发包和主项目构建依赖
sudo apt install /srv/microduck/debs/microduck-speech-runtime*.deb
sudo apt build-dep .

# 3. 编译并生成所有主项目 deb 包
dpkg-buildpackage -us -uc -b
```

如果只想快速 CMake 编译调试，不打 deb 包：

```sh
cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr -DMICRODUCK_BUILD_LOCAL_ASR=ON
cmake --build build
```

每个模块都有对应的 `MICRODUCK_BUILD_*` 开关（如 `CAM`、`IMU`、`GAMEPAD`、`VOICE`、`VIEW`、`CONTROL`、`TOOLS`、`BSP`），默认全开。`CONTROL` 使用 json-c 和 ONNX Runtime。Debian 构建从 `microduck-speech-runtime-dev` 获取头文件和库，`dh_shlibdeps` 生成运行依赖，`robotd` 通过安装时的 RPATH 加载多架构目录下的 `microduck/libonnxruntime.so`。`VOICE` 或 `LOCAL_ASR` 还需 Sherpa-ONNX。将 `MICRODUCK_BUILD_CONTROL`、`MICRODUCK_BUILD_VOICE`、`MICRODUCK_BUILD_LOCAL_ASR` 同时设为 `OFF` 即可在无推理 SDK 的环境编译其余模块。`MICRODUCK_SPEECH_RUNTIME_DIR` 可指定含 `include/` 和 `lib/` 的本地 SDK。

所有外部下载依赖都有锁文件做版本和哈希校验：

- [image/base.lock](../image/base.lock)：Radxa 官方 KDE 基础镜像
- [image/rsdk/rsdk.lock](../image/rsdk/rsdk.lock)：rsdk 源码版本
- [packaging/speech-runtime/runtime.lock](../packaging/speech-runtime/runtime.lock)：Sherpa-ONNX 2.0.3 + ONNX Runtime 1.28.2
- [packaging/voice-models/manifest.json](../packaging/voice-models/manifest.json)：唤醒模型、VAD 和唤醒词

## APT 包源

软件源托管在 GitHub Pages 上，分**正式源**（根目录）和**测试源**（`/testing/`），共用同一个签名公钥 `/etc/apt/keyrings/microduck.gpg`。

正式源地址：

```text
deb [signed-by=/etc/apt/keyrings/microduck.gpg] https://zhangstudylife.github.io/microduck-zero3w/ ./
```

### 在板子上试用测试版

保留正式源不动，加上测试源后用 `-t testing` 指定安装即可（平时 `apt upgrade` 不会自动拉测试版）：

```sh
echo 'deb [signed-by=/etc/apt/keyrings/microduck.gpg] https://zhangstudylife.github.io/microduck-zero3w/testing/ ./' | sudo tee /etc/apt/sources.list.d/microduck-testing.list
sudo apt update
sudo apt-get -t testing install microduck-zero3w-full
```

### 发版流程

发版分两步，保证板子上测过的包和最终正式包完全一致，不会重新编译：

1. **发测试版**：在已合并到 `main` 的提交上打 `v0.1.3-rc.1` 标签，CI 自动编译测试并发布到 `/testing/`。如果要改再发 `v0.1.3-rc.2`。
2. **推正式版**：板子实测没问题后，在**同一个提交**上打正式标签 `v0.1.3`，CI 自动校验并把测试源里的原包搬到正式源，同时建好 GitHub Release。正式源会保留上一版本方便回退。

### 本地临时源

开发调试时如果想直接从本机目录装 deb（需装 `apt-utils`）：

```sh
packaging/apt-repo/build-repo.sh /srv/microduck/debs
```

然后在 apt 源里写 `deb [trusted=yes] file:/srv/microduck/debs ./`。

## 制作整机镜像与 CI

仓库支持两种方式直接打刷机镜像（`.img.xz`，预装整套软件和正式源）：

- **基于官方镜像改制**（推荐，CI 托管即可跑）：在支持 loop 设备的 arm64 Linux 上跑 `sudo image/build-from-official-rootfs.sh <deb目录> <输出目录>`。基于 Radxa 官方 KDE 镜像改造，默认进命令行模式。
- **rsdk 无桌面 CLI 镜像**：见 [image/rsdk/README.md](../image/rsdk/README.md)。

GitHub Actions 平时会自动在 ARM64 环境下做完整编译、静态检查、ASan/UBSan 单元测试，还会在真实的 Radxa Bookworm 根文件系统里模拟安装、升级、降级和拉起守护进程测试。手动触发镜像构建示例：

```sh
gh workflow run build-image.yml -f package_run=<包构建的run_id> -f route=official-b1
```

## 加新模块时的几个约定

1. 在根目录 `CMakeLists.txt` 接入新目录，守护进程加对应的 `MICRODUCK_BUILD_*` 开关。
2. 公共库用 `microduck_library` 导出为 `microduck::<名字>`，头文件放 `include/microduck/`，放进 `libmicroduck0` / `libmicroduck-dev`。
3. 新守护进程在 `debian/control` 加分包并写对应 `.install`；systemd unit 跑在 `microduck:microduck` 下（带 `NoNewPrivileges=yes`、`RuntimeDirectoryMode=0750`、`UMask=0007`）；socket 路径统一登记到 `paths.hpp`。
4. 在 `tests/CMakeLists.txt` 补上 CTest 用例。
5. 把新包、服务和 socket 补进 `tools/ci/install-test.sh` 和 `tools/board/selftest.py`。
