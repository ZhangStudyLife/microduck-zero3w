# S288 舵机与关节控制（`microduck-control`）

`robotd` 负责接管 S288 电机总线（`/dev/spidev1.0` 发送、`/dev/ttyS4` 接收，每 20 ms 轮询一次 ID 0–14），管理关节标定和位置控制。

> **安全提醒**：为了防止板子一开机就接管电机，`microduck-control.service` 安装后**默认是关闭的**。启动后，挂在总线上的电机会收到**模式 0（锁定）**指令——注意锁定不是撤力，只是锁住当前位置。真正做位置控制需要另外对关节执行使能（`arm`）。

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
robotctl joint calibrate NAME      # 交互式标定单个关节（零点 → 远端 → 近端 → 回中）
robotctl joint arm NAME            # 使能关节并保持当前位置
robotctl joint move NAME 15        # 移动到指定机械角度（单位：度）
robotctl joint home NAME           # 回到标定零点
robotctl joint stop NAME           # 停止该关节位置控制
robotctl lock-all                  # 全部切回模式 0 锁定
robotctl --help                    # 查看完整命令列表
```

## 关节标定文件

标定数据保存在 `/var/lib/microduck/control/joints.conf`。每台机器的机械零点和限位都不一样，**升级或重装软件不会覆盖这个文件**。

如果是给同一台机器重刷系统，可以在首次启动服务前，把原来的 `joints.conf` 拷回这个路径并设好权限：

```sh
sudo chown microduck:microduck /var/lib/microduck/control/joints.conf
sudo chmod 0600 /var/lib/microduck/control/joints.conf
```

本机程序通过 `/run/microduck/control/control.sock` 和 `robotd` 通信。
