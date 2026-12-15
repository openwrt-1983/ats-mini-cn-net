### 修复：网络电视实测帧率从 11fps 提升到接近 25fps（b225）

用户把推流从 8fps 提到 25fps 后，左栏实测仍只有 11fps。排查发现瓶颈不在 ESP32 软解，而在收流方式：

- `NetTV.cpp` 的 `MAX_BYTES_PER_TICK` 只有 8192 字节，而一帧 220×166 q12 的 JPEG 通常 10–15 KB，导致**一帧要 2 个 tick 才读完**；
- 收完一帧后又把 `httpHeadersDone` 置回 `false`，让下一整个 tick 只调用 `skipHeadersNB()` 跳 multipart header、**一帧都不画**；
- 合计每帧 3 个 tick，板子 loop 约 33Hz，3÷33 ≈ 90ms/帧 → 正好是观察到的 11fps。

而 `pumpFrameNB()` 的 `RX_WAIT_SOI` 阶段靠 hunt-FF-D8 本来就能跳过所有 `--boundary`/`Content-Type` 文本，那个重置是多余的。

修复（仅固件，服务端不用动）：
- `MAX_BYTES_PER_TICK` 8192 → 32768，一帧一个 tick 读完（仍受 `client.available()` 约束，非阻塞，远低于 5s Task WDT）；
- 删除收帧后的 `httpHeadersDone = false`，`httpHeadersDone` 只在建立新连接时置 false（跳真正的 HTTP 响应头）。

每帧从 3 tick 降到 1 tick，理论上 33fps，受推流端 25fps 上限约束，实测应接近 24–25fps。备份 `backup_pre_fps24_20261130_185516/`。
