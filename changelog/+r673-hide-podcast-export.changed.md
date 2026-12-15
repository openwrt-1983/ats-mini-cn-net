# R673（2026-12-14 23:12）导出配置不再写 netradio.podcast（老单条 RSS 遗留字段）

## 背景
阿龙在 `/backup.txt` 第 222 行发现 `netradio.podcast=https://anchor.fm/s/10bfbcf64/podcast/rss`，指令「屏蔽掉，不要让他显现在导出的配置文件里面」。

这条是早期只支持一条播客 RSS 时的遗留字段（`netradio.cfg` 的 `pod,` 行 / `cfgPodUrl`），网页上早已没有输入框，内容与订阅表第一条「飞-圆桌派」相同（迁移兜底时复制过去的死数据）。R665 曾按「除钩子外都写配置」补了导出，才让它出现在配置里。

## 改动（Backup.cpp `backupBuildTo()` 一处）
注释掉 R665 加的 `backupValue(out, "netradio.podcast", netRadioPodcastUrl())`，留 R673 说明注释与「恢复时取消注释」的原行。

- **导入端** `applyNetRadioBackup()` 的 `if(name=="podcast")` 分支**保留**——老配置 txt 若含此行仍可读回，不破坏兼容；新导出的配置不再写它。
- **播客订阅表**（`# ---- 播客：RSS 订阅地址 ----`，13 条 `组名,URL`）导出照常，不受影响。

## 边界
只改导出段一处，内部 SRAM / 外部 PSRAM 零改动；Audio.cpp 限速（R672）、连接、变频、WiFi、堆一概未动。

## 回退
备份 `ats-mini/backup_pre_r673_no_podcast_export_20261214_2312/`；或 `git revert <R673 commit>`；恢复导出只需取消那行注释。
