# R491 切集前留足清理时间 + 挡住后台计数探测（2026-12-09）

## 现象

播客播完一集跳下一集时卡在「准备中 → 等待」，一直不出声。日志：

```
402s HE-AAC 结尾规避 2471/2474s
405s eof HE-AAC切集清堆 owner3 堆19/8KB 等3000ms
405s pod 切下一集 1/1092
408s net 拒绝播放 堆11/8KB→6KB 需10KB 《NO.263...》
408s net IDLE门槛拒绝 播客切集交给准备状态机 不重启
415s pod 准备超10秒 继续等到5分钟
```

## 根因

1. R240 原意是「跳下一个之前多空一些时间清理上一集、准备下一集」，但后来等待被压到 **3 秒**，堆最大连续块只从 8KB 掉到 6KB，起播需要 10KB，凑不出来。
2. 切集时 `playerState` 被置为 `NETRADIO_IDLE`，而后台播客计数探测只在 `PLAYING`/`CONNECTING` 时让路——状态一变 IDLE，探测正好在这段清理窗口里反复抓 RSS（日志 410~561s 一串「计数探测失败 用时=10008ms」），继续抢内部堆和网络。

## 修改（NetRadio.cpp / NetRadio.h / Podcast.cpp）

- 新增 `g_nextEpisodePreparing` 标志与 `netRadioSetNextPreparing(bool)`；置位期间 `netRadioPlayPending()` 返回 true，后台 RSS 探测任务入口、探测开始前、读循环三处一律让路。60 秒自动失效，避免下一集长期起不来时探测被永久饿死；下一集进入 PLAYING 后自动清除。
- HE-AAC 结尾规避分支与自然播放结束分支：切集清堆等待 **3 秒 → 10 秒**（最多 100 次 ×100ms，堆一够就提前走），恢复 R240 原意。
- 两处等待开始前置位「准备中」，全程 `netShareTrimMemory(false)` 每 1 秒复量一次。

## 验证

- `git diff --check` 干净；改动仅 3 个源码文件 + 本 changelog。
- 本轮只改源码并同步，**未编译、未打包、未复制固件、未发 Release**（按规矩等明确指令）。

## 注意

用户没有导入网络补丁（板子日志 `net no config patch found on LittleFS`），本问题与连接/连接无关；日志里的 `try stream / direct+stream+direct all failed` 只是失败文本，不代表连接在运行。
