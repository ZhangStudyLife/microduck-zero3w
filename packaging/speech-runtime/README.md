# 语音运行库打包

把上游预编译好的 **Sherpa-ONNX（含 RKNN）** 和 **ONNX Runtime** 打包成 Debian 的 `.deb`，供主项目编译和运行语音服务用。版本和文件哈希都锁在 `runtime.lock` 里。

## 怎么打

在 Debian 12 Bookworm arm64 机器上先装好构建工具和 RKNN 库（`curl python3 dpkg-dev binutils patchelf rknpu2-rk356x`），然后在仓库根目录执行：

```sh
packaging/speech-runtime/build-deb.sh /srv/microduck/debs
```

会在目标目录生成两个包：

- `microduck-speech-runtime`：板子运行时需要的共享库。
- `microduck-speech-runtime-dev`：头文件和 `pkg-config` 文件（装上它才能编译主项目的语音模块）。
