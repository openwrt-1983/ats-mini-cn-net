# R620 Web 独立「调试」页（2026-12-13）

## 背景

阿龙要求：在 Web 导航栏专门立一个「调试」页，放在「设置」与「Wi-Fi」之间，
把排查问题最常用的两项——堆统计调试钩子、音频输出接线——集中进去，一个
「保存并重启」统一生效，省得在几个页面之间来回翻。

## 改了什么

- 新建 `PageDebug.h`：调试页 HTML，含两块
  - 堆统计调试钩子（勾选框 + 两步使用路径 + 内部 SRAM 代价 + 不进配置文件/备份说明）
  - 音频输出接线（I2S 三脚 + 音频输出板型）
  - 底部一个「保存并重启」；页尾链接 `/heap`、`/log`。
- `PageCommon.h`：导航栏在「设置」与「Wi-Fi」之间插入 `{"调试", "/debug"}`。
- `Web.cpp`：
  - include `PageDebug.h`；前向声明 `webDebugPage` / `webSetDebug`。
  - 注册 `/debug` GET（登录校验 + PSRAM 零复制发送）与 `/debug` POST。
  - `webDebugPage()`：钩子意图值读 `htRtcOn()`（RTC），引脚/板型读 `netRadioPins()` /
    `netRadioBoard()`，占位符与模板一一对应（已逐项核对）。
  - `webSetDebug()`：钩子 `htRtcSet()` 只写 RTC；板型 `netRadioSetBoard()`；
    引脚复用 `webNetRadioParsePins()` + `netRadioSetPins()`（同一套 1~48 且不重复校验）；
    最后 `netRadioRequestReboot(2000)`——该函数在 `rebootRequest` 已置位时不改 `rebootAt`，
    与 `netRadioSetPins` 内部安排的 2 秒重启幂等，不会提前或延后；返回 14 秒回调试页的等待页。

## 兼容性

- 原设置页的堆统计勾选框、原网络播放页的音频输出接线**都保留**，本页是集中入口，
  不删原处，避免破坏既有操作路径。
- 连接 / NetStream / Audio 取流 / InBuff 2MB 一律零改动。

## 堆影响

- **内部堆 SRAM**：0 新增（仅复用现有 int 局部变量与 webPage 的 PSRAM 缓冲）。
- **外部堆 PSRAM**：0 新增（页面走现有 `webPage()` 的 PSRAM 缓冲池，与其它页一致）。
- 堆统计钩子本身的约 7KB 内部 SRAM 占用规则不变：只在勾选时按需分配。

## 状态与回退

- 备份：`ats-mini/backup_pre_r620_debug_page_20261213_1504/`
  （Web.cpp / PageCommon.h / PageConfig.h / 修改台账.md 改前副本）。
- `git diff --check` 通过；模板占位符与渲染 key 逐项核对一致。
- 编译：本机 SSH `./build.sh 16M`（build-tag 由中断的那次编译推到 b588）。
- 回退：`git revert <R620 commit>`，或备份目录覆盖回去（注意 `PageDebug.h` 为新增文件需单独删除）。
