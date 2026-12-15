# R541 — Web 页脚增加 CPU 频率与双核占用率（动态刷新）

## 背景
阿龙指定 Web 页面最下面那块（内部堆/PSRAM 三行页脚）加一行 CPU 信息：

```
CPU：频率 240 MHz / 已用 99 % / 空闲 1 %
（数值必须随页面生成实时变化，不能写死）
```

## 先查官方文档（规则34）
- ESP-IDF v6.1.1 Speed Optimization：启用 `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS` 后可用 FreeRTOS 运行时间统计 API；`esp_timer_get_time()` 提供微秒墙钟。
  https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/performance/speed.html
- ESP-IDF FreeRTOS Additions：`esp_register_freertos_idle_hook_for_cpu()` 与 idle/tick hook 官方说明；本项目最终未用 hook，而用运行时间计数器。
  https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/system/freertos_additions.html
- FreeRTOS 官方 Task Utilities：`uxTaskGetSystemState()` / `ulTaskGetIdleRunTimeCounter()` / `ulTaskGetIdleRunTimePercent()` 的语义与注意事项；官方明确「idle time 只有在无同级空闲任务、无 tickless idle 时才是真正的空闲时间」。
  https://www.freertos.org/a00021.html
- 本机 Arduino-ESP32 3.3.12（乐鑫官方核心）头文件实证：
  - `cores/esp32/esp32-hal-cpu.h` → `uint32_t getCpuFrequencyMhz();`
  - `tools/esp32s3-libs/3.3.12/include/freertos/esp_additions/include/freertos/idf_additions.h` → `ulTaskGetIdleRunTimeCounterForCore(BaseType_t xCoreID)`
  - `portmacro.h` → 运行时间计数器在 `CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER=y` 时取 `esp_timer_get_time()`（单位微秒）
- 项目 `build/.../sdkconfig` 已确认：`CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y`、`CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER=y`、双核（非 SMP 模式）、`CONFIG_PM_ENABLE` 未开（无动态调频/轻睡眠干扰）。

## 改动
### PageCommon.h（页脚模板）
页脚从三行变四行，新增：

```
CPU：频率 {{cpu_mhz}} MHz / 已用 {{cpu_used}} % / 空闲 {{cpu_free}} %<BR>
```

### Web.cpp（数值来源）
1. 新增 `webCpuStats()`：频率取 Arduino 官方 `getCpuFrequencyMhz()`；占用率用 ESP-IDF 按核 idle 运行时间计数器 `ulTaskGetIdleRunTimeCounterForCore(0/1)`。
2. 以「本次页面生成 − 上次页面生成」为采样窗口（最短 200 ms，太短则沿用上次值），用 `esp_timer_get_time()` 算墙钟跨度；32 位计数器用无符号减法天然抗回绕。
3. 双核总容量 = `跨度 × 2`，空闲 = 两个核 idle 计数器增量之和，占用 = `(总容量 − 空闲) / 总容量`，四舍五入并钳到 0~100%。**每次刷新都重新计算，不是固定值。**
4. `webPage()` 把 3 个新占位符填进页脚，沿用 PSRAM 页面缓冲 + 零复制发送，不额外占内部堆。

## 编译与分发
- SSH 编译 16M 成功（`REMOTE_EXIT=0`），产物 **b502**，merged MD5 `8896691494dd75a2c038a365c4d01bcd`；二进制内嵌戳 `ats-mini-cn-net 2026-12-10 19:34:48`（上机以 `/log` 的 `fw=` 为准）。
- 按规则35三处一致：源码 `out/16M/`、归档 `/mnt/sdb1/esp32/bin/`、桌面 `~/Desktop/` 各放一个 `ats-mini_16M.merged-b502.bin`，MD5 三处一致；桌面旧 b500 已用 `gio trash` 移入回收站。
- 编译无新增告警（Web.cpp 新函数告警 0；剩余为项目原有告警）。

## 备份
`ats-mini/backup_pre_r541_20261210_1929/`（Web.cpp / PageCommon.h 改前副本）。
