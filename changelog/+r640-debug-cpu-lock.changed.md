# R640 — Web 调试页增加 CPU 锁频（2026-12-13 21:24）

阿龙要求：「在 web 那边调试里面添加 4 个选项，分别是 80MHz、160MHz、240MHz、内部设定。勾选了之后，重启之后就会锁定这个频率，锁定勾选的频率。这些个也不写配置文件，都是作为临时使用用的。」

## 改动

- `ats-mini/PageDebug.h`：调试页新增「CPU 频率锁定」一组 4 个单选项（内部设定 / 80 / 160 / 240 MHz），附使用说明：软件重启生效、断电及重刷失效、不写配置文件。
- `ats-mini/NetRadio.h`：新增 `cpuFreqLockGet()` / `cpuFreqLockSet(uint32_t)` 声明。
- `ats-mini/NetRadio.cpp`：
  - 新增 magic 校验的 `RTC_NOINIT_ATTR` 两个 uint32_t（RTC 慢内存，不占内部/外部堆），0 = 内部设定，80/160/240 = 锁定档。
  - `netRadioTick()` 变频段开头加一个分支：锁频非 0 时直接 `setCpuFrequencyMhz(锁定档)`，跳过起播满速窗口、UI 预升频、全部升/降档判据与冷却；锁频为 0 时走原来的完整判据，原阈值（80 档>40 升、160 档<30 降/>80 升、240 档<70 降）、计数、窗口一字未改。
- `ats-mini/Web.cpp`：`/debug` 渲染读 RTC 决定哪一项 CHECKED；保存时解析 `cpulock` 参数写 RTC（非法值 400 拒绝，未提交时保持原值）；等待页提示补上「CPU 锁频」。

## 不变

- 连接 / NetStream / Audio 取流 / InBuff 2MB / 堆统计钩子 / 音频接线：零改动。
- 内部堆(SRAM)、外部堆(PSRAM)：零新增（2 个 uint32_t 在 RTC 慢内存）。
- 不写 NVS、不进备份；仅软件重启保留，断电或重刷固件即失效。

## 改前备份

`ats-mini/backup_pre_r640_cpulock_20261213_2124/`（NetRadio.cpp / NetRadio.h / Web.cpp / PageDebug.h / 修改台账.md）。

## 状态

已改、`git diff --check` 干净、占位符 12 个全配对；**未编译、未刷机、未提交**（工作区另有 R629/R639 等未提交改动，NetRadio.cpp 混在同一文件，无法干净只挑本次 hunk 提交）。回退：备份目录五个文件覆盖回去重编。
