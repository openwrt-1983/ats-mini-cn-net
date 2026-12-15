# R543：收音机「默认启动」弹窗去掉前缀、剩余文字居中

日期：2026-12-10 19:52~19:56

## 阿龙要求
收音机主菜单里的「默认启动」点开后弹出的那个中央小窗口，把窗口里"默认启动"四个字去掉，剩下的字（网络播放/收音机）居中显示。明确是**收音机界面**的改动，不是网络播放。

## 定位
- 弹窗入口：收音机主菜单 →「默认启动」(`Menu.cpp` MENU_DEFAULT_BOOT)。
- 绘制：`Draw.cpp` 在收音机布局和网络播放布局都调 `defaultBootAskDraw()` → 委托 `drawNetValueBox()`。
- 文字来源：`Menu.cpp` `drawNetValueBox()` 里 `defaultBootAskUi` 分支，原 `snprintf(text, sizeof(text), "默认启动 %s", ...)`，显示成「默认启动 收音机」/「默认启动 网络播放」。

## 改动
- 只改 `Menu.cpp` 一处：`"默认启动 %s"` → `"%s"`，弹窗只显示当前选项「网络播放」/「收音机」。
- 居中无需改代码：该窗口本来就是 `spr.setTextDatum(MC_DATUM)` + 框宽 `spr.textWidth(text, FONT_LARGE)+24` 随文字自适应，去掉前缀后剩下的字自动居中、框也自动收窄贴合。

## 关于官方文档
本次是应用界面文案 + 复用现有居中的绘制逻辑，不涉及乐鑫平台 API 行为变更；开工已按规矩例检工具/MCP（VS Code 1.150.0 在、MCP 配置在、端点 HTTP 405 活着），本会话乐鑫文档工具未加载，按规则34退回官方文档站确认无对应 API 争议点后动手。

## 编译/分发
- 系统 SSH 编译 16M 成功，产物 **b503**，0 error；14 个 warning 均为项目原有（NetConn/Podcast/SysLog/Utils/Menu/Web 等），非本次引入。
- merged：`ats-mini_16M.merged-b503.bin`，MD5 `6ea9ab80103d676d81a158d1b8f86b68`。
- 按规则35三处一致分发：源码 `out/16M/`、`/mnt/sdb1/esp32/bin/`、`~/Desktop/`，三处 MD5 一致；桌面旧 b502 已 `gio trash`，只留 b503（merged 单文件）。
- build-tag 由编译脚本自增到 b504（下一版号，非本版）。

## 未动
- 硬件收音机 SI4732 逻辑、网络播放、音频解码、其它菜单文案一律未动。
- 改前备份：`ats-mini/backup_pre_r543_20261210_1952/Menu.cpp`。
