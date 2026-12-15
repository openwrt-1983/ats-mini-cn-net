# R562 — async_tcp 任务栈 16384→9216（省 7KB 内部堆）

- 背景：阿龙要省内部堆，问那 16KB 能否降到 9KB、能否挪到 PSRAM。
- 能否挪 PSRAM：**不能**，且 async_tcp 最不能挪。①项目 R102 实证——网络浏览任务栈挪 PSRAM 后写 LittleFS 时 flash 关 cache → 栈被切断 → panic（ESP-IDF 硬限制：flash cache 禁用时片外 RAM 不可访问）。②OTA 上传 handler 就跑在 async_tcp 任务上下文里，上传=写 Flash，挪 PSRAM 等于每次上传复现 R102。③库 `AsyncTCP.cpp:369-382` 的 `customTaskCreateUniversal` 用的是 `xTaskCreatePinnedToCore`/`xTaskCreate`，无 WithCaps 版，要挪得改库源码 + 面对 R357/R358 删 PSRAM 栈任务崩溃的坑。
- 降 9KB 依据：板子实测（b529 带 R561 钩子，`captures/heap-report-live-20261211-1730.txt`）`async_tcp` 创建 16384B、vTaskList 历史最低剩余 12660B → 峰值仅用 3724B≈3.7KB。9216B 留约 5.5KB 余量，够。该数据是 18:01 OTA 上传测试之前抓的，未覆盖上传时 handler 栈峰值，故刷机后需复测上传并看 high water mark 复核（剩余掉到 2KB 以下则回收一点）。
- 改法：`ats-mini/build_opt.h` 一行 `CONFIG_ASYNC_TCP_STACK_SIZE` 16384→9216。不挪 PSRAM、不改库、不改播放/握手逻辑。
- 编译：本机 SSH 标准配方 `./build.sh 16M` → **b530**，25 秒，0 error（仅项目原有 volatile warning）。app 3,739,104 B（22%）、全局 139,812 B（42%）；16M merged MD5 `4166a50f558608393e29184b9d12d140`，已复制到 `/mnt/sdb1/esp32/bin/`。版本串 ats-mini-cn-net 无后缀，编译戳以刷机后板子 /log 的 fw= 为准。
- 待阿龙：刷 b530 后测一次 OTA 上传，并抓 /log 或 /heap 看 async_tcp 剩余栈复核 9KB 是否够。
