# 无桌面 CLI 镜像制作（rsdk）

用来生成不带桌面环境的 Zero 3W Debian 12 刷机镜像，里面会预装 `microduck-zero3w-full`。

## 怎么跑

在配好 Radxa `rsdk` 环境、能跑 arm64 容器且有 `sudo` 权限的 Linux 机器上，到仓库根目录执行：

```sh
image/rsdk/build.sh /srv/microduck/debs /srv/microduck/out
```

- 第一个参数：事先编好的本地 `.deb` 包目录。
- 第二个参数：镜像输出目录。

脚本会自动按 `rsdk.lock` 拉取固定版本的 `rsdk`，套上 `microduck-cli.jsonnet` 装好整套 MicroDuck 包，并清理掉临时构建源。完成后会在输出目录生成 `microduck-zero3w-bookworm-cli.img.xz`。
