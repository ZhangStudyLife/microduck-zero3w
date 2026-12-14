# VL53L8CX Ultra Lite Driver

Source: https://github.com/STMicroelectronics/x-cube-tof1/tree/c12709c3ac802d91dd2a215178f53cb94c024709/Drivers/BSP/Components/vl53l8cx

X-CUBE-TOF1 tag `v3.4.3`, commit `c12709c3ac802d91dd2a215178f53cb94c024709`.
ULD revision `VL53L8CX_2.0.0`. The checksums below describe the upstream files.
The local `vl53l8cx_api.c` validates the wire header and bounds before parsing
blocks from SPI (local SHA256 `0320475d4b69aaaa3f1847e7e2b6affa00fa97daaccd228d80b452b964ca65f7`).
The Linux platform implementation is in `libs/vl53l8cx/src/`.

| File | SHA256 |
| --- | --- |
| LICENSE.md | 7707229c030f124b07fd08594488db57e38e3d86888a0f574f404dae63b2845e |
| vl53l8cx_api.c | 7e370b8018b2d4bf1354e7bde3b85d4030707e73676f2825837cb8958ccb6cc1 |
| vl53l8cx_api.h | c7fc8b7aea8bf7f1e74953339990ad4ec08e7da5c2d77b1cb55438279a32e492 |
| vl53l8cx_buffers.h | 3b834927e23e24eb0fe540132b4413b8df815f347abcfbe5f9a0dde4cbc84109 |
