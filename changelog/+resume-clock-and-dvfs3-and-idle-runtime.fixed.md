# R487 / R488 / R489（2026-12-09）——续播时钟对齐 + CPU 三档变频 + idle runtime 占用率

阿龙 13:05 一次性拍板四条改动，按规则 34 查官方文档 + 网搜交叉验证后动手。
改前备份 `ats-mini/*.bak-pre-r487-20261209_130518`（NetRadio.cpp / ats-mini.ino / Common.h），
`git diff --check` 干净。本次只动 `NetRadio.cpp`、`ats-mini.ino` 两个文件。

## R487 续播时间归零 + 播完不切下一集（治本）

**根因**（b462 板日志坐实）：库内 Range 续播（src=2）后 `setDefaults` 清播放时钟，
`applyResumeAfterHeader` 在 M4A 首声前拿不到 `m_total_samples_in_file`(=0)，把进度基准
算成 0 → 时钟从 2 秒重新数。`netRadioElapsed()` 优先信任库的 >0 小值，把真实位置
2290 的缓存覆盖；HE-AAC 结尾规避 `cur+3>=dur`（cur=181 vs dur=2474）永远够不着，
播到文件尾卡死、不切下一集。

**改法**（NetRadio.cpp）：
- 新增 `resumeTimeOffset`；续播成功那一刻用 `dur × saved / getFileSize()` 反推真实已播秒数。
- `netRadioElapsed()` 在 `cur < offset` 时返回 `offset + cur`，显示从 2290 秒接续。
- HE-AAC 结尾规避改用带偏移的 `netRadioElapsed()`，`dur` 用 midFailDurCache 兜底。
- 新集起播清 offset，不污染其它场景。

**验收**：续播后 `/log` 应见 `net 续播时钟对齐 byte=18562306/20031023 偏移~2290s`，
显示从 38 分钟接续而非 0:01，播到尾触发 `HE-AAC 结尾规避` 切下一集。

## R488 CPU 三档变频（70/50 阈值）

阿龙定：三档都用起来、阈值 70/50、检测 1 秒、升档立即、降档持续 60 秒。

**改法**（NetRadio.cpp PLAYING 判据）：
- `strcmp(netRadioCodecName(),"M4A")==0` → 全程锁 240（含 HE-AAC 与 AAC-LC，从 R485
  的 HE-AAC 判据放宽到所有 M4A 容器）。
- MP3：CPU >70% 升 240（**升档立即，绕过 2s 冷却**）；50~70% 中间带保持；
  <50% 连续满 60 秒逐档降（240→160→80，每降一档重新计 60 秒）。
- 新增 `cpuLowSince` 低占用计时器；升档/中间带/退出网播清零。
- 非网播仍锁 80，连接中/起播仍锁 240（R232 老规矩不动）。

## R489 uxTaskGetSystemState → idle runtime 计数

**依据**：乐鑫 ESP-IDF FreeRTOS 文档明确 `uxTaskGetSystemState()`「intended for
debugging use only as its use results in the scheduler remaining suspended for an
extended period」——每秒调一次在 CPU 95% 的 HE-AAC 播放时加剧卡顿。

**改法**（ats-mini.ino）：改用官方 `ulTaskGetIdleRunTimeCounterForCore(0/1)`，
直接读双核 IDLE 累计运行计数（与旧法同源微秒级、不遍历任务、不挂起调度器、
不受 CPU 频率影响，适配三档变频）。分母用墙钟 `dtMs × 2核 × 1000 计数/ms`。
`cpuUsagePercent()` 接口不变，NetRadio.cpp 判据零改动。

**频率依据**：本地 S3 工具链 3.3.12 `portmacro.h:517` 坐实
`portGET_RUN_TIME_COUNTER_VALUE() = esp_timer_get_time()` = 1MHz；
旧日志 5 秒总 1015 万 ≈ 203 万/秒（双核 × 1MHz）印证。

## 已知风险（本轮未改，一次只改一条）

- 三档降到 80MHz 时 UI 整屏重绘会从 240MHz 的 170~220ms 涨到 ~500ms+，
  旋钮操作可能变顿（阿龙明确要三档，知情）。
- 内部堆稳态碎片 20KB/最大块 6KB 未解决，深挖要单独立项。
- idle runtime 计数器 32 位约 71 分钟回绕一次，届时可能误判满负载（安全侧升 240，非致命）。
