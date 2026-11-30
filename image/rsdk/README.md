# Radxa CLI 镜像

在具备 rsdk 构建工具、可运行 arm64 用户态并有 sudo 权限的 Linux 环境中，从项目根目录执行：

```sh
image/rsdk/build.sh /srv/microduck/debs /srv/microduck/out
```

脚本按 rsdk.lock 中的仓库和 commit 浅检出源码，并按该提交初始化子模块。合入 microduck-cli.jsonnet 后构建 radxa-zero3 bookworm cli，安装本地包仓中的 microduck-zero3w-full。输出为 microduck-zero3w-bookworm-cli.img.xz。安装结束后移除构建用包仓、APT 源条目和 pin。
