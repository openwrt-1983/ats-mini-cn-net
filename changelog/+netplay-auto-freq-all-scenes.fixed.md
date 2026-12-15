# R545：网络播放全场景自动变频（收音机固定 80 不变）

日期：2026-12-10 20:08~20:14

## 阿龙要求
- 收音机界面（SI4732 硬件播）**固定 80 MHz，不要动**。
- 只有**网络播放**这边改：除了 M4A（含 AAC，中央台那种）锁 240 这一条例外保留外，其它场景（桌面没动弹、空闲、连接中、MP3 播放）全部按 CPU 占用率自动升降档，最低降到 80，上限 240 不变。
- 降档门槛保持现在的"低于 50% 连续满 60 秒才降一档、逐档降"。
- 睡眠：最低那一档（80）。

## 官方依据（规则34）
开工例检通过（VS Code 1.150.0、乐鑫 MCP 配置在、端点 HTTP 405）。本会话乐鑫文档工具未加载，按规则34退回官方文档站：ESP-IDF v6.1.1 Power Management（esp32s3）明确 ESP32-S3 支持 80/160/240 MHz 三档、APB 恒 80、变频有 PM 锁保护——https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/system/power_management.html 。本次沿用项目既有手写 `setCpuFrequencyMhz()` 变频，不引入 ESP-IDF 自动 DFS（音频实时性优先）。

## 改动（2 个文件）
1. `ats-mini.ino` loop 采样条件：`netRadioState() != NETRADIO_IDLE` → `netRadioState() != NETRADIO_IDLE || currentCmd == CMD_NETPLAY`。让人在网播界面即使没在播也每秒采样 CPU 占用，否则桌面上没数据时判据看不到负载、无法自动降档。收音机/其它界面仍不采样（占用率 0，那边固定 80 不看它）。
2. `NetRadio.cpp` `netRadioTick()` 变频判据：
   - 取消原来"`st != NETRADIO_PLAYING` → 锁 240"分支（这是桌面没动弹一直 240 的根因）。
   - 唯一锁 240 例外收紧为"正在播 M4A 容器"（`st == PLAYING && codec == M4A`）；空闲/连接/暂停/MP3 播放统一走占用率三档。
   - 新增 `sleepOn()` 分支强制 80，防止变频判据把睡眠频率升上去。
   - `!netBusy`（非网播，收音机/设置页）→ 固定 80，不变。
   - 三档判据本体不变：>70% 或占用率未采到(0) 立即升 240；50~70% 保持；<50% 连续 60 秒降一档 240→160→80，每档再等 60 秒；升档绕过 2 秒冷却、降档受 2 秒冷却约束。

## 效果
- 收音机界面：固定 80（未动）。
- 网播桌面没在播：现在会按真实占用率自动降档，空闲约 2 分钟（240→160→80）降到 80；一有负载（>70%）立即升回 240。
- 播 AAC/M4A 台：仍全程锁 240（重解码降档会 I2S 补静音→爆音）。
- 睡眠：强制 80。

## 编译/分发
- 系统 SSH 编译 16M 成功，产物 **b504**，0 error；14 个 warning 均项目原有。
- merged：`ats-mini_16M.merged-b504.bin`，MD5 `2fd512b7a1a61acbf575c9e08920255b`。
- 规则35三处一致分发：源码 `out/16M/`、`/mnt/sdb1/esp32/bin/`、`~/Desktop/`，MD5 一致；桌面旧 b503 已 `gio trash`，只留 b504（merged 单文件）。build-tag 编译脚本自增到 b505。
- 改前备份：`ats-mini/backup_pre_r545_20261210_2008/`（NetRadio.cpp、ats-mini.ino）。

## 顺带纠正
上一节（第二十六节）答疑里"收音机界面固定 240"是错误说法，正确为固定 80；以本节和第二十七节为准。
