# R504：下一集准备窗口用 9KB 门槛，修 b473 现场「堆21/9KB、需10KB」被拒

阿龙反馈 b473 下「下一集不播放」。抓 `http://192.168.1.101/log` 铁证：

```text
1367s eof HE-AAC切集清堆 owner3 堆21/9KB 等60000ms
1367s pod 切下一集 1/1092
1370s net 拒绝播放 堆22/9KB→9KB 需10 NO.263《宇宙探索编辑部》-你能让理想照进现实吗
1370s net IDLE门槛拒绝 播客切集交给准备状态机 不重启
1377s pod 准备超10秒 继续等到5分钟
```

上一集播完清理了 60 秒，内部堆稳定在 21KB/最大连续块 9KB，普通起播门槛 10KB 差 1KB；R495 准备中重试又被 `>=10KB` 卡住，于是一直停在「准备中」直到 5 分钟报失败。不是 WiFi 开/关、R499~R503 引起的。

## 改动（NetRadio.cpp）

新增 `NET_NEXT_MIN_HEAP = 9KB`，**只在播客切下一集的准备窗口**替代 10KB 门槛：

1. EOF 切集等堆：`needNext` 用 9KB，9KB 一到就交下一集，不再空等满 60 秒。
2. IDLE 门槛：`owner==PODCAST && netRadioNextPreparing()` 时 `need` 用 9KB，其它点播/电台/文件仍 10KB。
3. 任务接单 `needFile`：同样的播客切集窗口用 9KB，避免 IDLE 放过、任务里又被 10KB 挡下。
4. R495 准备中重试：堆判据从 10KB 改成 9KB，让 9KB 现场能真正发起重试。

9KB 只是「放进库里试分配」的预判值；TLS 16KB 记录缓冲已在 PSRAM（`netTlsCalloc`），真不够库自身报错走既有失败路径，不会静默或崩溃。普通播放门槛不变。

改前备份 `ats-mini/NetRadio.cpp.bak-pre-r504-20261209_183409`（改前 MD5 `a2dc0e0a5135e03a2dc0eeae99c4cbfa`，与备份一致）。
