# R643 — 精简 R588 诊断日志，让 conn/avail 真值不再被截断

## 背景
b619 实测数据胶囊 2304k WAV：R642 修好了硬停流（起播 ready=1、全程 win>0、无"20秒没有音频"），
但取流速度只有 ~64KB/s（需 288KB/s），而定位根因必需的 `avail` 真值一直拿不到——
R588 日志行末尾的 `conn= avail=` 总被切掉。

## 截断根因（查证）
- `AUDIO_LOG_IMPL`（Audio.h:730）自动加 `[Audio.cpp:5244 processWebFile] ` 前缀（32B）；
- 回调 `onAudioInfo`（NetRadio.cpp:1340）剥 ANSI 后 `sysLog("aud", "%s", clean)`；
- `sysLog()`（SysLog.cpp:117）把整行塞进固定 `SYSLOG_LEN=110` 字节槽（SysLog.h:12），`snprintf` 硬截断。
- 整行 = `109s aud ` + 前缀32B + 消息，原消息 77B → 合计 118B > 110，`conn/avail` 必然被切。

## 改动（只改 Audio.cpp:5244 一行日志文本）
格式串 `R588 fill={} win={}B/2s need={} br={} cap={} pos={} conn={} avail={}`
→ `R588 f={} w={} br={} cap={} con={} ava={}`
- 删 `n`(need 恒 4096，无诊断价值)、删 `p`(pos，hb 日志已有"位x/s")
- 缩短 fill→f / win→w / conn→con / avail→ava，保留 f/w/br/cap/con/ava 全关键字段
- 最坏值（uptime 5 位、文件 38MB）整行约 102B < 110，avail 不再被切

**零堆影响**：内部 SRAM / 外部 PSRAM 均无新增；不动 AUDIO_LOG_IMPL 前缀、回调、sysLog 缓冲、
取流逻辑(R642)、R641 限速、连接/LaneStream、InBuff、解码、变频、钩子。仅日志文本。

## 验证
- 改前 Audio.cpp MD5 `ec41dbdfd766a67659f34579a1460302`，改后 `cbbb36f85e11597071ff05099b765c20`
- diff 仅 R588 一处，`git diff --check` 干净
- 2026-12-13 23:04 编译 **b620**：本机 SSH `./build.sh 16M` REMOTE_EXIT=0、0 error；
  Sketch 3662359B(21%)、全局 133172B(40%，与上版持平=零新增)
- 16M merged MD5 `72a28aef73137381dcdf65748e0a9ac1` →
  `/mnt/sdb1/esp32/bin/ats-mini_16M-b620-r588-shortlog.merged.bin`（两端一致）
- 内嵌 fw 戳以刷机后 `/log` 为准；备份 `backup_pre_r643_r588_log_20261213_2301/`

## 状态
已编译复制入 bin/，**未刷机**（待阿龙刷 b620 实测，抓到完整 `ava=` 后定位 64KB/s 根因）。
