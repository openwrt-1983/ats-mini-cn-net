# R490（2026-12-09）——播放中快进/快退「假跳转」根治

阿龙授权「按你说的这个方法修，修完编译 + 好好审查」。改前备份
`ats-mini/backup_pre_r490_20261209_1411/Audio.cpp` 与 `Audio.h`，
`git diff --check` 干净。本次只动 `libraries/ESP32AudioI2S/src/Audio.cpp` 与 `Audio.h`。

## 根因（板日志 + 源码双向坐实）

播客播放中（m_f_stream=true）按快进/快退，界面时间立刻变，但音频字节位置没动：
- `netRadioTask` 主循环（NetRadio.cpp:2016）调 `audio.setTimeOffset()`；
- `setTimeOffset()`（Audio.cpp）只写了 `m_resumeFilePos` 和 `m_samples_since_start`，
  **没有执行真正的 Range seek**，只是把进度显示改了；
- 真正执行跳转的 `applyResumeAfterHeader() → newInBuffStart()`（含 HTTP Range、
  InBuff.reset()、解码器 clear、M4A 按 stsz 帧对齐、m_audioDataReadPtr 还原）
  的调用点，原来只在 `processWebFile()` / `processLocalFile()` 的
  `if (!m_f_stream)` 分支里（起播头阶段），播放中 m_f_stream=true 永远进不去。
- 残留的 `m_resumeFilePos` 会在后续重连起播时被误消费，进一步造成位置错乱。
- 日志铁证：`1322s click1` → `1329s 位777/2474` → `1334s 位2416/2474`，
  全程无 Range 日志，随后 `1388s HE-AAC 结尾规避` 当作播完切下一集。

## 任务架构与竞态（本次设计依据）

- **netRadioTask**：`audio.loop()` → `processWebFile()` / `processLocalFile()`，
  用 `audioFileRead()` 往 InBuff 写流数据。
- **audioTask**（独立任务）：`playAudioData()` 持 `mutex_audioTaskIsDecoding`
  从 InBuff 读数据解码，入口 `if (m_f_lockInBuffer) return`。
- `setTimeOffset()` 与 `processWebFile()` 都在 netRadioTask 主循环内顺序执行
  （先置位、后 `audio.loop()`），不存在跨任务读写 `m_f_seekPending` 的竞态。

## 改法（R490）

1. **Audio.h**：新增 `bool m_f_seekPending`（播放中 seek 请求待消费标志）；
   `newInBuffStart()` / `applyResumeAfterHeader()` 增加 `bool allowMidPlay=false`
   参数，播放中传 true 放开 `controlCounter==100` 守卫。
2. **setDefaults()**：换流时清 `m_f_seekPending`，丢弃未消费的残留请求。
3. **setTimeOffset()**：写 `m_resumeFilePos` 后，若 `m_f_stream` 则置
   `m_f_seekPending=true`；非播放中沿用原路径（首次起播仍由
   `applyResumeAfterHeader` 在头阶段消费），不动旧行为。
4. **processWebFile() / processLocalFile()**：在常规 `audioFileRead()` **之前**
   新增消费点：`if (m_f_stream && m_f_seekPending)` → 清标志 → 记目标字节 →
   复用 `applyResumeAfterHeader(..., true)` 真正跳转 → 无论成败都 `return`
   （本轮不再灌旧位置数据）。
   - **竞态保护**：`newInBuffStart()` 内部拿 `mutex_audioTaskIsDecoding` 并置
     `m_f_lockInBuffer`，挡住 audioTask 的 `playAudioData()` 边解边读；
     消费点 return 挡住本任务继续 `audioFileRead` 写旧数据。
   - **失败语义**：网络源 `m_resumeIsMemory=false` → 走 src=3 续播链，不切集；
     本地/SMB 源 `true` → 回退音频起点重读，不 stopSong。
   - M4A 的 stsz 帧对齐由 `m4a_correctResumeFilePos()` 原有逻辑完成。
5. **进度基准**：`applyResumeAfterHeader` 成功后按实际落点重算
   `m_samples_since_start`，配合 R487 的续播时钟偏移，显示与音频一致。

## 验收

播放中快进/快退，`/log` 应见 `R490 web mid-play seek OK target=... landed=...`，
音频从目标位置接续（不再只变时间不动内容）；连按多次 detent 只消费一次；
M4A/HE-AAC 无破音（stsz 对齐生效）；快退越过起点有 clamp 保护；失败不切集。
