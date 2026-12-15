# R496：把能安全挪的内存从内部堆挪到 PSRAM（外部堆）

阿龙质疑「能挪的都挪了吗」，逐个审计全部内部分配点后，按安全条件挪动，不能挪的列清楚原因。

## 本次挪到 PSRAM 的（已改源码）

1. `Backup.cpp` `sRestoreChunk[4096]` → `EXT_RAM_BSS_ATTR`，落 `.ext_ram.bss`，省 4KB 内部堆。纯 readBytes 数据缓冲，不写 Flash、不在中断访问。
2. `Menu.cpp` `mediaHeadFor` 的 `buf[4096]` → `EXT_RAM_BSS_ATTR`，省 4KB 内部堆。纯网络 peek 数据缓冲。
3. `Podcast.cpp` `podcount` 任务栈 8192 → `xTaskCreatePinnedToCoreWithCaps(... MALLOC_CAP_SPIRAM)`，省 8KB 内部连续堆；带失败回退到内部堆。该任务常驻、不自删除、只读网络计数不写 Flash，满足 PSRAM 栈安全三条件。

## 不能挪的（及原因，保持内部堆）

- **audio 静态栈 24KB**：实时解码任务（优先级 5），栈上有 faad 大数组，必须低延迟内部 RAM；且 HE-AAC 解码期间可能写 Flash。
- **netradio / diag / netbrowse / podfetch / mhead 任务栈**：这些任务体内会写 LittleFS（配置、续播、缓存、fw stamp 等）。Flash 写期间 cache 禁用，PSRAM 栈不可访问 → 崩。
- **自删除任务**（podfetch/mhead 用 `vTaskDelete(nullptr)`）：R358 已踩坑，WithCaps 栈自删除会崩在 vTaskSwitchContext，且栈不回收。
- **playReserve 16KB malloc**：这是故意预占内部连续堆的 Reserve，用来保障起播 10KB 门槛，挪到 PSRAM 就失去意义。
- **TLS / 音频数据缓冲 / 连接读缓冲 / LANE 槽 / probe 栈**：早已在 PSRAM。
- **faad 解码器栈上数组 + SBR 矩阵**：解码器固有开销，栈数组不能挪。

## 结论

内部堆从 75KB 掉到 20KB 的主因是常驻任务栈 + 解码瞬态 + 碎片，不是「没挪」。本次又释放 16KB 内部堆（4+4+8），剩余大头受实时性/Flash 写/自删除三重约束，不能挪。

备份：`ats-mini/backup_pre_psram_move_20261209_1545/`。未刷机、未发 Release。
