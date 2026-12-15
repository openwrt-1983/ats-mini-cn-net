# R555：修编码器"首次刷机进网播 / 睡眠唤醒后要转两下才动一格"（2026-12-10 22:48 阿龙反馈）

## 现象
- 第一次刷机进入网络播放后、收音机睡眠唤醒后，编码器要**转两下才动一格**；动过两下之后就正常，之后再软重启也没事。

## 根因（逐行读码 + quadrature 状态表推演，非猜）
- `Rotary.cpp` 用 quadrature 状态机解码 A/B 相。`setHalfStep()` 里 `state = R_START` 是**硬编码初值，从不按当前引脚电平同步**。
- half-step 表有两个自稳态：`pins=11 → state R_START`、`pins=00 → state H_START_M`。
- 若上电/唤醒瞬间旋钮停在 `00` 相位、state 却是 `R_START`（错配），第一次转动的前半程边沿只用于把状态机推进到自稳态、不输出方向——CW 要 4 个边沿（两个 detent）才出第一个方向；同步后只要 2 个边沿（一个 detent）。这正是"转两下才动一格、之后正常"。
- 软重启 RAM 不丢、state 已对齐 → "重启没事"，进一步印证是相位失配而非硬件问题。
- 睡眠唤醒路径 `cpuOffSleepEnter()` detach 了 ISR，睡眠期间旋钮被转动改变 A/B 电平但 state 不更新；唤醒后只 `attachInterrupt` + `consumeEncoderCounts()`（清计数），**没有同步 state** → 每次唤醒都复现。

## 修复（库层正解，不动菜单/变频逻辑）
- `Rotary.h/.cpp` 新增 `Rotary::sync()`：读当前 A/B 电平（`gpio_input_get()`，与 ISR 同源），把 state 设为对应自稳态（half-step：`00→H_START_M`、`01→R_CW_BEGIN`、`10→H_CCW_BEGIN`、`11→R_START`）。
- `setHalfStep()` 末尾统一调用 `sync()` → 构造期（首次上电）、NVS/菜单/Web 切换半步模式后自动对齐。
- `ats-mini.ino` 新增 `encoderSync()` 包装；setup() 挂载中断前再 sync 一次（上拉电平此刻完全稳定）。
- `Utils.cpp` `cpuOffSleepEnter()` 唤醒后、`consumeEncoderCounts()` 之后调 `encoderSync()` → 每次睡眠唤醒对齐。
- `full-step` 机型不用，保守归 R_START。

## 规则34（先官方）
- 开工例检通过（VS Code 1.150.0、乐鑫 MCP 配置在、端点 HTTP 405；本会话乐鑫工具未加载退回官方文档站）。
- 乐鑫官方 ESP32-S3 GPIO 文档确认 `gpio_get_level()`/`gpio_input_get()` 可读当前输入电平、sleep 唤醒后 GPIO 需检查/重配；quadrature 状态机相位同步属库逻辑、官方未覆盖，按状态表逐格推演定案。

## 编译 / 分发
- SSH 编译 16M **b515**，0 error（warning 均项目原有）；merged MD5 `0f83c0b1dca270ad47f2213832a1bed2`。
- 规则35三处一致：`out/16M/` + `/mnt/sdb1/esp32/bin/` + `~/Desktop/`，桌面旧 b514 `gio trash`、bin 旧 b514 精确 `rm -f`，只留 b515；build-tag 自增 b516。
- 备份 `ats-mini/backup_pre_r555_20261210_2248/`（Rotary.h/.cpp、ats-mini.ino、Common.h、Utils.cpp，.gitignore 忽略只留本地）。

## 待验证
1. 刷 b515 后首次进网播：旋钮**第一下**就应动一格。
2. 收音机睡眠（CPU sleep）唤醒后：旋钮第一下就应动一格。
3. 音量/调谐/菜单/网播翻页各方向无回归；加速（快转多格）正常；半步模式切换后第一下正常。
