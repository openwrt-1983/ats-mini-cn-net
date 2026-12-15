# R548：修起播满速窗口常驻导致不降频（2026-12-10 21:22）

## 现象
R547（b508）加了"进入 CONNECTING 起 30 秒 240 满速"后，现场播 10 分钟（uptime 864s、pos 635s）频率始终 240、占用率仅 36~53% 也不降档。

## 根因
直播流周期性重连（取分段/缓冲）会反复 `PLAYING→CONNECTING→PLAYING`。原 R547 逻辑每次进入 CONNECTING 都执行 `cpuBoostUntil = millis()+30000`，窗口被无限续期、永不结束 → 占用率判据分支永远执行不到 → `cpuWant` 死钉 240。
（CONNECTING 置位点在 NetRadio.cpp 有十几处、多在播放循环内；1 秒级 HTTP 采样看不到瞬间闪变，但 netRadioTick 每拍都能看到。）

## 修复（仅 NetRadio.cpp 的 netRadioTick 变频段）
- 新增 `static bool cpuBoostArmed`（初始 true）：仅"本次会话尚未满速过"才允许起窗口。
- 进入 CONNECTING 时加 `cpuBoostArmed` 条件：首次起一次 30 秒窗口后立即置 false；后续重连再进 CONNECTING 不再续期 → 30 秒后必然回占用率判据。
- `!netBusy`（真正停播回 IDLE）时重新 arm=true，允许下次点播再满速一次。
- 加每秒一行诊断日志（tag=cpu）：`变频诊断 st/want/pct/boost剩余/low累计/cur/armed`，抓 /log 可定位判据卡点；确认修好后可删除。

## 未动
阈值（降 <70%/升 >80%/中间 70~80%）、时间门槛（连续 60 秒逐档、2 秒冷却）、收音机固定 80、M4A 锁 240、睡眠强制 80 都不变。

## 编译/分发
- SSH 编译 16M 产物 **b509**，0 error（warning 均项目原有），merged MD5 `df43273531ae742a181e322c0b015ccb`。
- 规则35三处一致（out/16M + /mnt/sdb1/esp32/bin/ + 桌面），桌面旧 b508 走回收站，只留 b509；build-tag 自增 b510。
- 备份 ats-mini/backup_pre_r548_20261210_2122/NetRadio.cpp（.gitignore 忽略、只留本地）。

## 规则34（先官方）
开工例检通过（VS Code 1.150.0、乐鑫 MCP 配置在、端点 HTTP 405；本会话乐鑫工具未加载退回官方文档站）。乐鑫官方 ESP32-S3 文档确认时间戳用有符号差值判断回绕安全；本次为纯逻辑修复，不涉频率档位/API。
