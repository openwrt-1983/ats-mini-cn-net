# R547 — 网播降档<70%/升档>80% + 起播30秒240满速（2026-12-10 20:55）

## 阿龙要求
1. CPU 占用低于 70% 就降档、高于 80% 就升档。
2. 新增：刚开始播放时持续 30 秒 240 满速——点击播放/开始播放后就算，只要按下编码器就开始算；有播放任务开始后不管有没有声音、在出声音之前就最高 240。
3. 改完编译并上传仓库。

## 改动（仅 `ats-mini/NetRadio.cpp`，`netRadioTick()` 变频段）
### ① 阈值 60/70 → 70/80
- 降档：`cpuPct < 60` → `cpuPct < 70`
- 中间保持带：`60~70%` → `70~80%`（`cpuPct >= 70` 保持、打断低占用累计，滞回防抖）
- 升档：`cpuPct > 70` → `cpuPct > 80`（立即升，绕过 2 秒冷却）
- 时间门槛不变：`<70%` 连续满 60 秒才降一档，逐档 240→160→80，每档重新计时、2 秒降档冷却

### ② 起播 30 秒 240 满速窗口（新增）
- 新增静态量 `cpuPrevState`（上一拍状态）、`cpuBoostUntil`（满速窗口截止绝对时间戳）。
- 每拍检测 `st == NETRADIO_CONNECTING && cpuPrevState != NETRADIO_CONNECTING`（即"进入 CONNECTING 的瞬间"）→ `cpuBoostUntil = millis() + 30000`。CONNECTING 是连接/缓冲阶段、还没出声音，符合"出声音之前就满速"。
- 覆盖所有起播路径：按编码器点播（netRadioToggle/netRadioPlay → playRequest）、Samba/WebDAV/播客/Subsonic 点播（fileRequest）、换台、自动下一集——它们最终都把 playerState 置为 CONNECTING。
- 窗口期内（`(int32_t)(cpuBoostUntil - millis()) > 0`，有符号差值防 millis 回绕）锁 240，不走占用率判据、不累计低占用；30 秒后回到正常三档判据，第一拍从零开始计时。
- 睡眠强制 80 优先于窗口（真在睡眠里不会起播）；退出网播立刻恢复 80。

## 未动
- 收音机（SI4732 硬件）固定 80 不动；M4A 容器播放锁 240 不变；睡眠强制 80 不变。
- 频率档位本身不变：ESP32-S3 支持 80/160/240 MHz、APB_MAX=80MHz（乐鑫官方 Power Management 文档确认），本次只改判据百分比与起播窗口，不涉及 API/档位。

## 编译与分发
- 系统 SSH 编译 16M 成功，产物 **b508**，0 error（warning 均为项目原有）。
- merged MD5 `7d6a4b753f4640dbb154717c6049729f`，16,777,216 字节。
- 规则35三处一致：`out/16M/`、`/mnt/sdb1/esp32/bin/`、`~/Desktop/`，桌面旧 b507 已 `gio trash`、bin 旧 b507 精确删除，只留 b508 单文件。
- build-tag 编译脚本自增到 b509（下一版号，非可刷）。

## 备份
`ats-mini/backup_pre_r547_20261210_2055/NetRadio.cpp`
