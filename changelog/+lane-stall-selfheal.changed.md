# R609 按序重组死锁自愈（源码已改，未编译）

## 问题
坚果云 1411kbps WAV（44MB）播到 88%（pos=38862848，块 593 起点=593×65536）后 pos 冻结：
- win=0B/2s 持续约 20 秒，fill 从 2MB 降到 4052（贴解码下限 4096）
- `lane ... got 0KB/s`，5 路并发全部停止供数，但 lane 仍 active、无重连/无 TLS 重建
- 触发“文件 20 秒没有音频”→ IDLE + lastFail

## 根因（抓日志实证，非堆/变频/连接/码率）
LaneStream 严格按序交付：`available()/read()` 只认 `_readPos/_chunk` 这一块且必须 state==2(READY)。
块 593 那一路连接假死（available()==0 但连接没断、仍占 slot 被算作 active）→ pump 永远填不满它 →
schedule() 因 active 数够而不补派 → 后面块即使全部下好也吐不出来 → 死锁 → win=0 → 20s 报失败。
这是老 bug，R596~R608 从未碰过派块/按序重组逻辑。

## 改法（只改 ats-mini/NetStream.cpp 的 LaneStream 类）
- `LaneSlot` 加 `lastProg` 进度时间戳；schedule() 派块时置 millis()，pump 读到任意字节（含 HTTP 头）刷新
- 新增 `checkStall()`（每秒 tick 第一行调用）：
  - 当前读取块 state==1(LOADING) 且 >3s 无进度 → 判该路假死 → closeLaneConn 关连接、释放槽、schedule() 重派该块
  - 当前读取块无槽（调度漏块）>3s → 同样补派
- `LANE_STALL_MS=3000`（正常一块 64KB，172KB/s 需求下 0.4s 下完，3s 无字节属明确异常）

## 不做什么
- 连接实现（DirectClient 类、NetStream::connect/openStream/pump 主路径）零改动（diff 计数 0）
- R607 单连接分流、R606 白名单三段式、码率/变频、堆、InBuff 2MB 一律不动
- SRAM/PSRAM 不新增（只加几个 uint32_t 时间戳字段）
- checkStall 用 closeLaneConn 按 _directMode 正确关连接：连接延后删防 UAF、直连 delete；对连接同样是有益的自愈，不改协议本身

## 状态
改前备份 `backup/backup_pre_r609_stall_selfheal_20261213_1114/`。
**未编译**（阿龙本条未授权），板上固件不含 R609。编译后验证：播到 88% 不再卡死、出现 `R609 stalled ... -> reschedule (self-heal)` 日志、播完不报问题。
