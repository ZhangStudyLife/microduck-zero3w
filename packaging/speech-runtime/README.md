# 语音运行库

在 Debian Bookworm arm64 构建机安装 curl、python3、dpkg-dev、binutils、patchelf 和 Radxa 的 rknpu2-rk356x，然后从项目根目录执行：

```sh
packaging/speech-runtime/build-deb.sh /srv/microduck/debs
```

runtime.lock 固定 Sherpa-ONNX 2.0.3 RKNN、配套 ONNX Runtime 1.28.2 和包版本。脚本校验两份归档，再校验三个共享库、Sherpa C 头及 ONNX Runtime 的全部 18 个头文件。onnxruntime_c_api.h 在 Linux 下还引用 onnxruntime_error_code.h 和 onnxruntime_ep_c_api.h。

运行包保留供应商 SONAME，通过 $ORIGIN 查找同目录依赖。DEBIAN/symbols 记录实际导出符号和精确软件包版本。开发包提供经校验的头文件及 microduck-speech-runtime.pc。安装两个包后即可通过 pkg-config 构建主项目。
