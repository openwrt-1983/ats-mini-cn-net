# R683 外部堆(PSRAM)动态化 + 空闲回收 + 分配前判断

日期：2026-12-15
范围：只动外部堆(PSRAM)的分配/回收策略，不动内部堆布局，不动连接(NetStream)与解码逻辑。

## 改了什么
- **音频 InBuff（最大 4MB）可回收**：`buffers.hpp` AudioBuffer 新增 `release()`
  （释放整块 PSRAM、保留互斥量、恢复 4MB 目标上限，下次 init 仍按当前可用量自适应夹取），
  `Audio::releaseInBuff()` 停流空闲时归还；HeapTrace 增 `htAudioBufferUntrack` 销账。
- **停播空闲 8 秒自动回收**：主任务 `netRadioTick()` 里定时调 `netPsramTrimIdle()`
  （只在 `IDLE && !running && !TV` 时释放；主任务串行，避免与界面/Web 并发）：
  InBuff(最大4MB) + 电视音频延迟环(1MB) + 蜻蜓台表(328KB) + 播客集列表(552KB)
  + Subsonic 表 + 搜索结果表。界面正开着的列表不释放（防止每帧重载）。
- **退出电视立即释放 1MB 音频延迟环**（原来只清队列，`tvDelayBuf` 永久常驻）。
- **蜻蜓导出文本不再永久缓存**：去掉 `qtfmTableTextTo()` 的静态 `sLast`（6000 台约
  576KB），改由调用方 free（Web/Backup/Qtfm 包装已同步）。
- **分配前回收 + 判断**：Qtfm/Podcast/Subsonic/NetTV 在预算不足时先 `netPsramReclaim()`
  再复判；非主任务（Web/后台探测/取歌单）只登记待回收，由主任务下一拍执行。
- 后台任务保护：播客 `podFetchState!=0`、Subsonic `subFetchState!=0`、蜻蜓导出
  `s_textBusy` 时不释放对应表。

## 预期效果
- 停播空闲后 PSRAM 回落：不再常驻 InBuff(≤4MB)、TV 延迟环(1MB)、蜻蜓/播客/搜索缓存。
- 再次播放/进入列表时按需重新分配/重读，全部带 512KB 安全余量判断，不会吃爆。

## 回退
`ats-mini/backup_pre_r683_dynpsram_20261215_1158/` 或 `git revert`。
