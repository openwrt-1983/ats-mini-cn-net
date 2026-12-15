# R682（2026-12-15）：外部堆(PSRAM)弹性按需分配 + 上限预算判断 + InBuff 扩到 4MB 自适应

## 需求
1. 改法一+二全做：电视 2MB 延迟队列+138KB 帧缓冲改为进入电视时分配、退出释放；
   播客/蜻蜓台表首次用到才分配。
2. 音频 InBuff 能不能再大一点；外部堆要"灵活运用、不要写死"，但上限要控制、加逻辑判断。
3. 核对堆统计钩子是不是被默认打开了。

## 改动（只动外部堆 PSRAM 的分配策略，不动播放/解码/连接逻辑）
- 新增 `ats-mini/PsramBudget.h`：统一 PSRAM 预算判断
  - `PSRAM_SAFETY_RESERVE = 512KB`：任何大块分配后至少给系统留 512KB；
  - `psramCanAlloc()`：空闲够、最大连续块够、分完仍留余量才允许分；
  - `psramClampSize()`：在 [下限, 上限] 间按当前可用量夹出可分配尺寸（4KB 对齐）。
- `ats-mini/NetTV.cpp`：
  - `netTvInit()` 只 `loadConfig()`，不再开机分配 138KB+2MB；
  - 新增 `tvAllocBuffers()`：进入电视时分配；分配前 `psramCanAlloc` 校验，不够直接
    拒绝进入（提示"内存不足"）；延迟队列上限 2MB、按可用量夹（下限 1MB），
    放不下 1MB 就退化为直画（原有降级路径）；
  - 新增 `tvFreeBuffers()`：`netTvExit()` 停流/清队列后释放全部电视缓冲并清空指针。
- `ats-mini/Qtfm.cpp`：`qtfmInit()` 不再读表/分 328KB；新增 `ensureLoaded()`，
  台表访问接口首次调用时才 `loadTable()`；`ensureStations()` 加 512KB 余量校验，
  PSRAM 不够时不锁死，下次再试。
- `ats-mini/Podcast.cpp`：`podcastInit()` 不再分配/读取订阅表；新增 `ensureFeedsLoaded()`，
  首次用到（菜单/网页/备份/探测/播放）才分配 41KB 并读 `/podcast.cfg`；
  `ensureFeeds()`/`ensureItems()` 加预算判断（items 552KB 仍按首次进订阅才分）。
- `ats-mini/libraries/ESP32AudioI2S/src/buffers.hpp`（InBuff）：
  - 目标上限 2MB → **4MB**（约 22s@1.4Mbps WAV / 32s@1Mbps FLAC）；
  - `init()` 真正分配前按当前空闲 PSRAM 自适应夹取：分完至少留 512KB，
    且不超过最大连续块；放不下 4MB 就按可用量降档（4KB 对齐，最低 256KB），
    原来的折半重试保留兜底；实际大小仍由 `inputBufferSize` 日志给出。
- `ats-mini/ats-mini.ino`：开机 `/log` 增一行 `堆统计调试钩子=开(上次RTC勾选)/关`，
  方便核对钩子实际状态（不改变开关逻辑）。

## 钩子说明（未改行为）
- `/debug` 页的「堆统计」勾选框 = 堆统计调试钩子（HeapTrace）；`/heap` 报告由它生成，
  关闭时 `/heap` 只打印"未启用"。
- 代码默认关（`s_htEnabled=false`，RTC magic 不匹配）。开关存 RTC 临时区：
  软重启、不断电刷机都会保留；只要上次勾选过就会一直开着，看起来像"默认打开"。
  取消勾选并保存重启，或彻底断电后再上电即可关闭；关闭时零额外占用。

## 未做 / 待办
- 本轮未编译（等阿龙明确说"编译"）；固件、MD5、分发待编译后补。
