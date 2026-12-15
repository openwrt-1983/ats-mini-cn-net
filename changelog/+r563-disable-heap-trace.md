# R563 关闭堆统计钩子 + 栈回 9K（2026-12-11，b534）

## 背景
阿龙排查完内部堆那 7KB 差异后，要求：栈改回 9K；后来为排查加的调试钩子全部禁用（不删除，留着以后用）；正常日志 /log 保留。

## 根因澄清（为什么带钩子空闲少 7KB）
之前说"钩子不占内部堆"只在"堆分配统计"口径成立：钩子不在堆里 malloc，但它有约 7KB 的 BSS 静态登记簿（htEntries[512]×12B=6144B + htStats[20]×48B=960B），是编译期从内部 SRAM 总量划走的，堆池总量因此缩小约 7KB，表现为空闲少 7KB。实测佐证：老版 12:20:35（无钩子）播放中已用176.5/空闲44.3KB（池≈220.8KB），b533（有钩子+16K栈）已用177.0/空闲36.4KB（池≈213.4KB），池差 7.4KB。

## 改动（全部保留代码，编译开关控制）
- `HeapTrace.h` 新增总开关 `HEAP_TRACE_ENABLED`（默认 0=关闭）。改成 1 重编即恢复 R560/R561 全部功能。
- `HeapTrace.cpp` 用 `#if HEAP_TRACE_ENABLED` 包住整段统计实现（登记簿静态数组/vTaskList/htReport），关闭时走 `#else` 透传 stub：htMalloc/htCalloc 直接 heap_caps_malloc/calloc，htFree 直接 heap_caps_free，htTrack/htUntrack/htTrackStatic 空操作 —— 与加钩子前行为完全一致，零 BSS、零额外开销。
- `Web.cpp` 的 `GET /heap` 路由同样用开关包住，关闭时不注册（自然 404）。
- `build_opt.h`：`CONFIG_ASYNC_TCP_STACK_SIZE` 16384→9216（栈回 9K）。
- 正常日志 `GET /log` 与原有 `/diag` `/probe` `/screenshot.bmp` 端点保留（原功能，不占常驻内存）。

## 编译与产物
- 本机 SSH `./build.sh 16M clean`（宏改动必须 clean 全量重编才生效）→ b534，0 error。
- 全局变量 139812B（带钩子）→ 133052B（关闭），少 6760B≈6.6KB，实证钩子 BSS 已移除。
- 16M merged MD5 `7f00efb6ee4517a1fd441fffc850f3c2`，归档 `/mnt/sdb1/esp32/bin/ats-mini_16M-b534-9K-noHook.merged.bin`。
- 版本串 ats-mini-cn-net 无后缀，编译戳以板子 /log 的 fw= 为准。

## 固件备份（阿龙要求）
- b534（9K+关钩子）：`bin/ats-mini_16M-b534-9K-noHook.merged.bin`
- b532（9K+钩子）、b533（16K+钩子）：阿龙已挪到 `bin/新建文件夹/`，源码 out/ 亦有留存。

## 预期
刷 b534 播放中国之声，空闲应回到约 43~44KB（9K栈比16K省7KB、钩子关闭再省约7KB，但对比基准老版12:20:35本身代码旧占得少，以同源码 b533 vs b534 对照更干净）。
