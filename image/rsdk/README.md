# Radxa CLI 镜像

使用已初始化子模块的 RadxaOS-SDK/rsdk 工作树。在其官方开发环境中执行下列命令，构建机需能运行 arm64 用户态、sudo、dpkg-scanpackages 和镜像生成工具。

```sh
/path/to/Zero3W/image/rsdk/build.sh /src/rsdk /srv/microduck/debs /srv/microduck/out
```

脚本使用上游工作树的 src 副本加载本项目 Jsonnet，调用 radxa-zero3 bookworm cli。内核及 bootloader 安装完成后，定制钩子从本地包仓安装 microduck-zero3w-full。输出为 microduck-zero3w-bookworm-cli.img.xz。安装结束后移除构建用包仓、APT 源条目和 pin，成品镜像使用系统配置的线上源更新。
