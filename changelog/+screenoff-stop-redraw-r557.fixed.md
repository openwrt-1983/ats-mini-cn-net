# R557 修复：熄屏时停止整屏重绘（亮屏才画）

## 问题（阿龙 2026-12-11 09:33 提出）
"我息屏的状态，你就把那个重绘全都给停止了，我都息屏了，你还在那里重绘有什么作用？只有唤醒了之后就再重绘，显示屏亮的时候就重绘，不亮的时候就把它关闭了。"

## 根因（逐行核对）
- 熄屏状态 = `netPanelOff`（`Menu.cpp` 静态量，经 `netPlayScreenOff()` 读取）。熄屏时 `netPanelSet(true)` 已经：背光 `ledcWrite(PIN_LCD_BL,0)`、`spr` 填黑、推一帧黑屏、`tft.sleep()`。
- 唤醒时 `netPanelSet(false)`：`tft.wakeup()`、恢复背光、置 `netWakeRedraw=true`；`netPlayTimersTick()` 消费该标志 → `needRedraw=true`，唤醒首帧必定整屏重画。
- 各局部快刷函数（`netLevelMeterFastTick`/`netPlayProgressFastTick`/`netPlaySpectrumFastTick`/`netPlayLaneFastTick`/`netPlayTitleFastTick`）内部**已有** `netPlayScreenOff()` 门控；动画定时器置位处（`ats-mini.ino:1525`）也已有门控。
- **唯一漏洞**：主循环整屏重绘入口 `ats-mini.ino:2179` 的 `if(needRedraw && currentCmd != CMD_NETTV)` **没有检查熄屏状态**。熄屏期间 WiFi 图标变化 / 菜单 tick / 目录加载 / 系统信息 / 媒体头探测等事件仍会置 `needRedraw`，于是照常执行 `drawScreen()` 整屏绘制（实测一帧 300~1500ms），屏幕是黑的却白抢 CPU，加剧播放卡顿。

## 修复（R557，仅一行判断）
- `ats-mini.ino:2179`：`if(needRedraw && currentCmd != CMD_NETTV)` → `if(needRedraw && currentCmd != CMD_NETTV && !netPlayScreenOff())`，把整屏 + 块内局部快刷一并拦掉。
- **唤醒不受影响**：`netPanelSet(false)` 清掉 `netPanelOff`，并置 `netWakeRedraw`；按压/长按/旋转/BLE 各唤醒路径也都显式置 `needRedraw=true`。所以唤醒那一拍门控打开，正常整屏重画，不会黑屏。
- 收音机侧无影响：`netPanelOff` 只在网播熄屏时为 true，收音机侧恒 false。

## 规则34（先官方）
开工例检通过（VS Code 1.150.0、乐鑫 MCP 配置在、端点 HTTP 405；本会话乐鑫工具未加载退回官方文档站）。本次是自有 UI 调度逻辑（熄屏跳过绘制），不涉及新 API / 新档位；面板 sleep/wake 用的是项目既有的 `tft.sleep()`/`tft.wakeup()`，沿用台账已登记的官方结论，不改底层。

## 编译 / 分发
- SSH 编译 16M：**b518**；merged 分发三处一致（`out/16M/` + `/mnt/sdb1/esp32/bin/` + `~/Desktop/`）。
- 备份 `ats-mini/backup_pre_r557_20261211_0933/`（.gitignore 忽略，只留本地）。

## 待验证
烧机 b518：① 网播播放中熄屏后，`/log` 不再出现 `慢 重画` / `R188F seg`，CPU 占用明显下降；② 转编码器 / 点一下 / 长按 / BLE 唤醒后屏幕立刻亮且画面正常（不会黑屏或停在旧画面）；③ 收音机侧作息屏/唤醒无回归。
