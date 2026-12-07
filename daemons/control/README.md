# S288 舵机与关节控制（`microduck-control`）

`robotd` 负责接管 S288 电机总线（`/dev/spidev1.0` 发送、`/dev/ttyS4` 接收，每 20 ms 轮询一次 ID 0–14），管理关节标定和位置控制。

控制服务默认关闭。启动、停用、标定和退出均发送 mode=1 零力矩，电机回报超时后才发送一帧 mode=0 清标志。已标定的关节可用单轴使能进入位置控制。

## 启动与停止

```sh
# 启用并立刻启动服务
sudo systemctl enable --now microduck-control.service

# 停止服务并取消开机自启
sudo systemctl disable --now microduck-control.service
```

## 常用命令（`robotctl`）

```sh
robotctl status                    # 查看总线和各在线电机状态
robotctl watch                     # 实时刷新状态
robotctl joints                    # 列出所有关节的标定与限位状态
robotctl joint calibrate NAME      # 交互式标定单个关节（零位 → 正向 → 负向 → 保存）
robotctl joint arm NAME            # 使能关节并保持当前位置
robotctl joint move NAME 15        # 移动到指定机械角度（单位：度）
robotctl joint home NAME           # 回到标定零点
robotctl joint stop NAME           # 停止该关节位置控制
robotctl relax-all                 # 全部撤力
robotctl policy dry-run            # 50 Hz 影子推理，保持零力矩
robotctl policy select MODEL       # 待机时切换到 policies/MODEL
robotctl policy start              # 启动带力矩策略
robotctl policy cmd VX VY WZ       # 更新平移和转向指令
robotctl policy stop               # 停止策略并全部撤力
robotctl policy trace              # 最近一次策略的末 150 拍，含起站和总线结果
robotctl home-all                  # 已使能轴按 30°/s 回零
robotctl --help                    # 查看完整命令列表
```

步行策略的板端实测数据和首次带力矩操作步骤见[实机验证清单](../../docs/walking-policy.md)。

策略运行流程对齐官方 `pollen-robotics/microduck`（`robotd/src/control.rs`）：启动后先用 1 秒开环平滑插值回 `stand` 站姿，满 1 秒即以当前姿态初始化滤波器并直接切入 50 Hz 纯 RL 闭环（一阶低通 `alpha` 与训练一致，无额外手写 PD 混入或接管门限）。运行中仅保留倾角 > 45°、IMU 超时和舵机故障/过温保护，全部撤力立即生效。

起站、接管、退出原因和每拍数据写入系统日志。用 `sudo journalctl -u microduck-control -b -o cat -g '^policy'` 读取本次开机记录，`-b -1` 读取上次开机。每次启动的 `policy_columns` 给出 CSV 列名，`policy_frame` 包含观测、模型动作和过渡后的下发目标。角度用 rad，角速度用 rad/s，`out` 是独立输出编码器角度，`tau` 是折算到关节端的估计力矩（Nm）。`read_mask`、`tx_mask`、`ack_mask` 分别记录第一轮有效反馈、第二轮完整写出和第二轮有效应答，位 0～9 对应舵机 ID，1023 表示十轴齐全。影子模式 `dry=1` 时，线上实际发送零力矩帧。

## 关节标定文件

标定数据保存在 `/var/lib/microduck/control/joints.conf`。每台机器的机械零点和限位都不一样，**升级或重装软件不会覆盖这个文件**。

如果是给同一台机器重刷系统，可以在首次启动服务前，把原来的 `joints.conf` 拷回这个路径并设好权限：

```sh
sudo chown microduck:microduck /var/lib/microduck/control/joints.conf
sudo chmod 0600 /var/lib/microduck/control/joints.conf
```

本机命令发往 `/run/microduck/control/control.sock`。`/run/microduck/control/state.sock` 以 25 Hz 推送 JSON 快照；两者均使用 Unix `SOCK_SEQPACKET`。逐拍 CSV 保存在 `/var/lib/microduck/control/policy_logs/`，文件名含 UTC 时间、会话号、dry/live 与模型名。默认模型位于同级 `policy/`，多模型选择文件为 `policies/active_model.txt`。
