# R497：补上之前说"治不了根"就没改的三招 + 重启自愈不写 Flash

阿龙指出：说过的解决方法就该改上去，哪怕和其它修复重叠，不合适再改回来；另外重启自愈路径的写 Flash 要去掉保护 Flash。按此落地。

## 改动（NetRadio.cpp / Podcast.cpp）

1. **切下一集时刷新挡探测窗口**：`netRadioNextPrepareBegin()` 补 `netRadioSetNextPreparing(true)`。原来只有 HE-AAC 结尾处置 preparing，切集函数只置 nextPrepStage，窗口可能已按旧时间戳到期，探测扑上来抢堆。
2. **挡探测窗口 60 秒→5 分钟**：`netRadioPlayPending()` 的窗口与准备状态机 5 分钟兜底对齐，避免 R493 等堆一放弃探测就同刻恢复。起播后 1509 行清标志，不会永久饿死探测。
3. **计数探测指数退避**：`Podcast.cpp` 固定 30s → 15/30/60/120/240s 封顶，失败越多重试越稀疏，不在切集窗口外疯狂抢堆抢网络。
4. **重启自愈去掉写 Flash**：R495 的 6 次重试重启路径删掉 `sysLogSaveFlash()`，改 `sysLog()` 写 PSRAM ring buffer（有 RTC 镜像，重启后 /log 仍看得到现场），保护 Flash。其它路径原有的 sysLogSaveFlash 不动。

## 说明

这些是防御性补强，与 R495（堆够重试+重启自愈）叠加而非替代。备份 `ats-mini/backup_pre_r497_20261209_1555/`。

**只改源码 + 同步，未编译、未复制固件、未发 Release**（阿龙明确指令）。
