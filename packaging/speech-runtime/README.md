# 语音运行库

在与目标一致的 Bookworm arm64 构建机上安装 dpkg-dev、binutils、patchelf、Radxa 的 rknpu2-rk356x 及其余运行依赖。输入一个明确的 SDK 目录，包含同一构建的 include/c-api.h、include/onnxruntime_c_api.h（支持 API 20）、头文件所引用的其他头，以及 lib/ 下完整的 arm64 共享库和相对符号链接。使用经板端验证并支持所选 RKNN 后端的 Sherpa 构建。版本参数标识这组实际二进制和头文件。

```sh
packaging/speech-runtime/build-deb.sh /srv/microduck/sdk 1.0.0 /srv/microduck/debs
```

运行包保留供应商 SONAME 和链接名，包内 DEBIAN/symbols 记录实际导出符号及 SDK 精确版本。私有库通过 $ORIGIN 查找同目录依赖。开发包提供头文件和 microduck-speech-runtime.pc。构建主项目之前同时安装这两个包。独立 CMake 开发也可传入 -DMICRODUCK_SPEECH_RUNTIME_DIR=/srv/microduck/sdk。
