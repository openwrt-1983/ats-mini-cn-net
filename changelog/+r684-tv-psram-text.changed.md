# R684 电视进入失败提示文案（PSRAM 空间不足）

- 文件：`ats-mini/NetTV.cpp`（`netTvEnter()`）
- 改动：`tvAllocBuffers()` 预算不足时 `statusShow` 文案 `"内存不足"` → `"PSRAM 空间不足"`（1 行，纯文案）。
- 未动逻辑、未动堆、未动连接；未编译。
