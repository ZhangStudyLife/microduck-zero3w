# MicroDuck Zero 3W 仓库工作约定

## 仓库结构

| 守护进程目录 | 职责 |
| --- | --- |
| `daemons/cam/` | IMX219 图像采集、MPP 硬件编码和视频流 |
| `daemons/imu/` | AT32 串口 IMU 遥测与配置 |
| `daemons/tof/` | VL53L8CX SPI 测距、热插拔与配置 |
| `daemons/gamepad/` | 蓝牙手柄输入、状态发布与振动控制 |
| `daemons/voice/` | 本地语音唤醒、云端和离线语音识别 |
| `daemons/view/` | 8080 端口的网页调试台，汇总服务状态并转发控制请求 |
| `daemons/control/` | S288 舵机总线调度、关节标定与位置控制，默认禁用 |

| 公共库目录 | 职责 |
| --- | --- |
| `libs/ipc/` | Unix socket、服务消息与共享路径 |
| `libs/s288/` | S288 舵机协议与总线访问 |
| `libs/at32_imu/` | AT32 IMU 协议、串口访问与配置工具 |
| `libs/vl53l8cx/` | VL53L8CX SPI 驱动、轮询调度和帧协议 |
| `libs/audio/` | 麦克风采集和扬声器播放 |
| `libs/speech/` | 豆包云端 ASR 与本地 ASR |

模块的构建入口见 `CMakeLists.txt`，进程和板端路径见 `docs/architecture.md`。

## 验证入口

- Windows 本地快速验证 `powershell -ExecutionPolicy Bypass -File tools/dev/verify.ps1`。
- Linux / WSL 快速验证 `bash tools/dev/verify.sh`，默认启用严格模式。
- 快速验证需要 Python 3.11+ 和 Ruff（`ruff` 或 `uvx`）。严格模式还要求 Node.js 和 Bash。
- 离线浏览器门禁用 `python tools/ci/view-e2e.py`，也可给快速验证加 `--view-e2e`（PowerShell 支持 `-ViewE2E`）。加 `--url http://10.29.0.9:8080` 可做实机只读冒烟（PowerShell 支持 `-Url`）。
- `host-tests` 包含 `voice-logic` 和 `fuzz-*` CTest，关闭 `MICRODUCK_BUILD_VOICE` 与 `MICRODUCK_BUILD_LOCAL_ASR` 时仍可运行。
- 可选端侧增量构建和测试 `tools/dev/verify.ps1 -Remote radxa@10.29.0.9`。需要免密 SSH，禁止硬编码密码。
- 板上只读采集用 `python3 tools/board/hil_bench.py`。开发机用 `python tools/board/hil_bench.py --remote radxa@10.29.0.9 --with-view-e2e`，可加 `--baseline <prev.json>` 或通过 `tools/dev/verify.ps1 -Hil -Remote radxa@10.29.0.9` 独立运行。
- 也可用 `MICRODUCK_BOARD_HOST` 指定板端地址。设置该变量后，可用 `--fast` 强制运行本地验证。
- 完整 CI 以 `.github/workflows/build-debs.yml` 为准，包含 ASan/UBSan、clang-tidy、CTest 和 rootfs install-test。

## 工程与硬件约束

- 目标板为 Radxa Zero 3W（RK3566，1 GB RAM，无风扇被动散热）。语音唤醒和 ASR 推理默认保持 `--threads 1`。`daemons/voice/BENCHMARK_REPORT.md` 记录了双线程反而更慢、SoC 升至 82 ℃ 并接近降频线。增加常驻内存或线程数前必须取得板端基准数据。
- 端侧 HIL 门禁要求 SoC 峰值不超过 78 ℃，在 1 GB RAM 预算内保留至少 180 MB 可用内存，语音 WAV 负样本零误触。正式基线使用相同负载和 WAV 样本，并采样 `--resource-seconds 60`。
- `microduck-control.service` 必须通过 `daemons/control/50-microduck-control.preset` 保持默认 `disabled`，绝不能开机自动接管 S288 舵机总线。
- 在板端运行 `at32-imuctl` 直接访问 IMU 串口前，先运行 `sudo systemctl stop microduck-imu`，确保串口独占。
- 新增 Unix socket 和配置路径统一登记在 `libs/ipc/include/microduck/ipc/paths.hpp`，新增 socket 同步接入 `tools/board/selftest.py`。`daemons/control` 可通过 `RUNTIME_DIRECTORY` 覆盖运行目录供宿主测试。
- 外部二进制、模型和镜像必须在锁文件中锁定，并验证 SHA256 或 SHA512。禁止无哈希裸下载。
- 禁止用删测试、放宽断言阈值或全局关闭 lint 规则来通过验证。交付时附实际运行的命令、退出码和关键输出。

## 0.2.0+ 强门禁交付要求

- 自 `0.2.0` 起，所有发往 `main` 的 PR、日常功能改动、代码精简与性能优化均必须严格遵守本仓库架构约定（见 `docs/architecture.md`）与本文件全部约束。
- 提交前必须通过本地门禁：`tools/dev/verify.ps1 -Strict -ViewE2E`（Windows）或 `bash tools/dev/verify.sh --view-e2e`（Linux / WSL）。
- 改动 C++ 源码时，必须在 Linux / ARM64 下通过 `-Wall -Wextra -Wformat=2 -Werror -fsanitize=address,undefined` 编译与全量 `ctest`，并维持 `gcovr` 核心行覆盖率棘轮（不低于 75%）。
- 涉及端侧性能、资源占用、语音、摄像头或 IMU 改动时，须在 PR 中附带 `tools/board/hil_bench.py` 实测或 `--baseline` 对比结果。
- 合并至 `main` 必须经由 PR 且 CI 全部门禁（`lint`、`view-e2e`、`packages`、`install-test`）全绿。
