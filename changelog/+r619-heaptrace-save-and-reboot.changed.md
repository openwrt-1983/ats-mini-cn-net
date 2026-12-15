# R619 堆调试钩子「保存并重启」一步完成（2026-12-13）

## 背景

R618 的 HeapTrace Web 开关要两步：设置页勾选 → 保存 → 再点下方「重启设备」，才生效。
阿龙要求改成一步：一个「保存并重启」按钮，保存好后约 1~3 秒自动重启（本版取 2 秒）。

## 改了什么

- `Web.cpp`：
  - 新增 `static std::atomic<bool> configRebootAfterSave{false}`。
  - `webSetConfig()` 读 `configreboot` 参数；在 `configSettings.mutex` 内与
    `configSettings.pending = true` 一并置位 flag；返回一张等待页（14 秒后自动回首页），
    不再 `redirect("/config")` 让用户对着马上断网的页面。
  - `webTick()` 在同一把锁内把配置交给 `prefsRequestSave(SAVE_SETTINGS, true)`、
    `pending = false` 之后 `exchange(false)` 消费 flag，调 `netRadioRequestReboot(2000)`。
    主 loop 的 `prefsTickTime()` 会在 2 秒内完成 NVS 落盘，`netRadioTick` 到点执行软件重启。
- `PageConfig.h`：调试组新增「应用堆调试开关」行 + 底部保存行并列两个 submit
  （`保存` / `保存并重启`，均带 `NAME="configreboot"`）；使用说明由四步改两步。
- `HeapTrace.cpp`：`/heap` 关闭态提示同步改成「勾选 → 保存并重启 → 访问 /heap」。

## 线程与时序（为什么不丢配置、不会卡住）

`webSetConfig` 在 HTTP 任务，`webTick` 在主任务。flag 与 pending 在同一把
`configSettings.mutex` 内置位/消费：要么 webTick 先处理老配置、随后 HTTP 置位等下一轮，
要么 HTTP 先置位、webTick 这一轮处理并消费。不存在「pending 已清但 flag 没人消费」
或「配置还没落盘就重启」的窗口。

## 堆影响

- **内部堆 SRAM**：新增 1 字节 atomic bool；HeapTrace 约 7KB 仍只在勾选时按需 malloc。
- **外部堆 PSRAM**：零改动。
- 连接 / NetStream / Audio 取流 / InBuff 2MB：零改动。

## 状态与回退

- 备份：`ats-mini/backup_pre_r619_heaptrace_save_reboot_20261213_1448/`
  （Web.cpp / PageConfig.h / HeapTrace.cpp / 修改台账.md 改前副本）。
- `git diff --check` 通过。**未编译**——阿龙未授权，等明确「编译」再走本机 SSH
  `./build.sh 16M`，版本号以板上 `/log` 的 `fw=` 为准。
- 回退：备份目录覆盖回去，或 `git revert <R619 commit>`。
