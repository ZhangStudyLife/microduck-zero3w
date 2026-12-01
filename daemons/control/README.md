# S288 关节控制

`microduck-control` 随整机包安装。服务初始为 disabled。启动后，`robotd` 每 20 ms 轮询 ID 0–14，通过 `/dev/ttyS4` 接收、`/dev/spidev1.0` 发送。挂在总线上的电机会收到模式 0 锁定指令。位置控制需要另外执行关节使能。

关节配置保存在 `/var/lib/microduck/control/joints.conf`。新装使用未标定模板，升级和重装保留已有值。迁移同一台机器时，可在首次启动前把原有九列 `joints.conf` 安装到此路径，属主设为 `microduck:microduck`、权限设为 `0600`。机械零点与限位按每台机器标定。

准备接管舵机总线时，手动启用服务并查看状态。

```sh
sudo systemctl enable --now microduck-control.service
robotctl status
robotctl joints
```

`robotctl joint calibrate NAME` 引导记录零点、两端限位和回中值。`robotctl --help` 列出关节、状态和锁定命令。客户端通过 `/run/microduck/control/control.sock` 访问服务。停止控制并取消下次开机启动可运行 `sudo systemctl disable --now microduck-control.service`。
