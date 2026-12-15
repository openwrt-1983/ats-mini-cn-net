# R685 lwIP TCP 接收窗口 65534 → 32768（修高速断流）

- 库：`~/.arduino15/packages/esp32/tools/esp32s3-libs/3.3.12/lib/liblwip.a`（由 `tools/lwip_rebuild/build.sh - 32768 0 48` 重编，MD5 `4de53de6f8d57a640012e5173b24f093`）
- 改动：`CONFIG_LWIP_TCP_WND_DEFAULT` 65534 → 32768（OOSEQ=0、RECVMBOX=48 不变）。
- 依据：乐鑫官方 Wi-Fi 性能文档要求 TCP 窗口与 WiFi 动态 RX 缓冲数匹配（本板 32 个 ≈51KB）；65534 超出接收缓冲导致高速时丢包、断流十几秒后突发。
- 未动源码/堆/连接；恢复旧库见台账 R685 回退方法。
