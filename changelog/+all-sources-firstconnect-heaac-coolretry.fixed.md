# R537（2026-12-10）：网络播放层"所有重连"全部纳入冷却自愈——补上首连失败 + HE-AAC 300s 缺口

## 背景
R536（同日 14:42）已把 R457「失败不落 IDLE + 冷却轮次重试」从仅播客扩展到所有来源，但只覆盖了**播放中**的四条失败分支（断流看护 / midFail×2 / noAudio），**漏掉了起播阶段与 HE-AAC 长等待失败**。阿龙反复强调"那一套所有重连全部生效、网络播放层面全部生效、重连以后重试播放"。本轮把剩余的重连失败路径全部纳入同一套自愈。

## 根因（为什么"改了还不续播"）
断网若发生在**点台/起播阶段**或**HE-AAC 长等待**，走的是这些路径，全都不在 R536 覆盖内，失败即落 IDLE 停死：
- 电台首连 `playRequest` 块：3 次连不上 → `playerState = IDLE` + failReport + `playerStation=-1`；
- 文件首连 `fileRequest` 块：3 次连不上 → `IDLE` + 报连接失败/静默切下一首；
- HE-AAC 300s 无音频（原地重连也救不活）→ `IDLE` + 报失败/切集。

## 改动（只动 ats-mini/NetRadio.cpp）
1. **电台首连失败**：`else`（3 次全败且非用户停播）改调 `netScheduleCooldownRetry(stations[play].name)`——保留 `playerStation=play` 供冷却块取 URL，保持 CONNECTING + 冷却重试，不落 IDLE、不弹失败页；成功分支补 `podReconRound/podReconNextAt` 归零。
2. **文件首连失败**：`else if(!stopRequest)` 改调 `netScheduleCooldownRetry(label)`——不落 IDLE、不报连接失败、不静默切下一首；用户主动停播仍走原报告/跳过逻辑。
3. **HE-AAC 300s 无音频**：失败 else（含原地重连未成）改调 `netScheduleCooldownRetry(...)`，不再落 IDLE/报失败/切集；用户停播分支保留原逻辑。
4. **HE-AAC 阶梯变量提升作用域**：`heaacStep/heaacLastFpos/heaacLastFill/heaacDataAt` 从块内 static 提升到文件作用域（在 `netScheduleCooldownRetry` 上方），并在冷却重连成功处置零——否则重连从头播时旧 fpos 游标大于新位置、数据流不再刷新，300s 判死会立刻重演。

## 刻意保留 IDLE（非重连场景，避免坏文件无限卡集）
用户停播（1546/1641）、格式屏蔽（1746）、内存不足（1825）、AAC 坏流 24 连错防 panic（2082）、非渐进 M4A 160s 索引超时（2368）、本地文件 20s 无声（2407）、正常播完切集（2598）、noAudio 终局（2753）。这些是"坏流/首连判死/正常切集"，不是"断网中途重连"。

## 校验
- 改前 MD5 `f8db681a32f66e761184058dcb4cf24c`；备份 `ats-mini/NetRadio.cpp.bak-pre-r537-20261210_1606`（与源一致）。
- `git diff --check` 通过；改动 58 增 23 删；heaac 变量定义唯一（仅文件作用域 1 处）。
- 逐处核对 10 个 IDLE 落点性质，确认均为非重连场景。

## 待实测
断网点台/切台、断网起播、HE-AAC 播客断网：网恢复后日志出现 `冷却结束 发起第N轮重连` → `第N轮重连成功 恢复播放`，自动继续播不落 IDLE；用户停播/坏流/正常切集行为不变。
