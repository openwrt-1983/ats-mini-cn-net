# R641 按码率按需取流（取流上限 = 码率×1.5）

- 日期：2026-12-13 21:45
- 发起人：阿龙。口径：1411kbps 约需 176KB/s、320kbps 约需 40KB/s 即可流畅，取流按需求的 1.5 倍给，就不会撞源站突发限速停供。

## 动机（证据链）

- b611（R634 删 `available()` 门后）实测：坚果云/数据胶囊 WAV 一轮冲到 `win≈596KB/s`（web 显示 700K），读到 pos≈4.3MB 后连续 `win=0` 十秒级 → 「文件 20 秒没有音频」判死。
- R634 的限制是「每轮最多 512KB」，主循环被 200ms 整屏重绘拖到 3~4 轮/秒，故峰值能冲到 500~700KB/s。
- 假设：源站按「瞬时速率」限流，冲太猛触发停供 → 按码率限速应能避开。

## 改动（仅 Audio.cpp，两处）

1. `processWebFile()` 取流目标上限 `r589Target`：由固定 `min(writeSpace, 512KB)` 改为 `min(writeSpace, r641Target)`。
   - `r641Target` 默认 512KB（码率未知 br=0 时维持原行为）。
   - 码率已知：`needPerSec = getBitRate()/8 × 1.5 = br*3/16`（B/s）；按距上轮实际经过时间 `dt` 算本轮额度 `quota = needPerSec × dt/1000`；dt 异常（>1s 或 <50ms，换台/停流恢复）按典型 300ms 轮间隔算。
   - 下限：quota ≥ 16KB（一个 TLS 记录）；起播 `InBuff < 8192`（2 个解码门槛）时放宽到 512KB 先填够，避免首声慢/underrun；上限 512KB 硬顶不变。
2. R588 诊断日志追加 `cap=` 字段 = 本轮 `r641Target`，用于验证限速是否生效（稳态 1411k 约 80KB/轮、起播填满时 524288）。

## 不碰的东西

- R634 删门后的读循环、16KB chunk、`audioFileRead`、连接连接、LaneStream、InBuff（2MB）、解码、变频、WiFi、钩子一概不动。
- 内部 SRAM / 外部 PSRAM 零新增分配（仅几个 uint32_t 局部变量 + 1 个 static）。

## 改前备份 / 回退

- `ats-mini/backup_pre_r641_bitrate_cap_20261213_2145/`（Audio.cpp 原 MD5 `4082e2dabd4ef90099749b8f1a467e7c`、修改台账.md）。
- 回退：备份目录 Audio.cpp 覆盖回去重编，或 git revert。

## 状态

- 已改，`git diff --check` 干净；改前备份 vs 当前 diff 仅上述两处。
- **未编译、未刷机**（阿龙本次只说「加上检测」，未授权编译）。
- 待验证：`cap=` 是否≈需求×轮间隔、`win` 是否从突发 700K 变为稳态 264KB/s、停流是否消失。
- 风险如实记录：本版验证「源站按瞬时速率限流」假设。若停流实为「卡在 read() 内部」或「按总量停供」，限速治不了——R637/R638 探针（conn/avail、STA 掉线）继续保留用于分辨。
