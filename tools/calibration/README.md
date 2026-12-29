# S288 机械标定

本地使用 `sudo -u microduck robotctl joints` 查看标定。支撑机身并确认总线空闲后，运行 `sudo -u microduck robotctl joint calibrate NAME_OR_ID`。按提示依次采集零点、远端、近端和回中位置。回中偏差不得超过 5 度，任一步输入其他文字即可取消。

直连采样使用 S288 模式 0 锁定。标定成功后原子更新 `/var/lib/microduck/control/joints.conf`。无常驻进程和网页控制接口。
