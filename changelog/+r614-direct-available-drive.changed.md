# R614 — 国内单连接 DirectTlsClient::available() 改驱动式，修数据胶囊/坚果云"一段一段卡"

## 现象（阿龙 2026-12-13 12:35 / 12:42）
刷 b580（含 R611 单连接 + R613 bioRecv 有限等待）后，数据胶囊、坚果云播 1411kbps WAV 仍"有点卡、一段一段的"。

## 日志取证（板端 /log 20 轮×15s，覆盖 8.8 分钟，captures/log-stutter-20261213_1235/）
- 板子 `fw=2026-12-13 12:13:43`（b580，含 R611+R613），errors=0、无看门狗、无失败、无重连 → 非崩溃/解码失败，纯取流吞吐不足。
- 1411kbps WAV 需 176.4KB/s；全程 253 个 2s 窗口 `win` 中位仅 88KB/s，72% 低于需求，`fill` 贴底（≤8KB，门槛 4096）142/253。
- **决定性铁证**：`win` 恒为 98304/114688/131072B = **16KB 整数倍**（6/7/8 条 TLS record），每秒只取 3~4 条 = 主循环频率。坚果云段 `fill` 呈锯齿（攒满→撞 win 低谷 94~126KB/s→掉到 3.6KB 断供→再攒），即"一段一段"本体；数据胶囊段更差，`win` 恒 98~131KB/s、播 8 分钟才到 94/250s。

## 根因（代码层，带行号）
`DirectTlsClient::available()`（NetStream.cpp:1979）用 `mbedtls_ssl_get_bytes_avail()`(1985) 只报不读 + `fdHasData()`(1987) select 零等待：一条 16KB record 读尽后 mbedLeft=0、下一段还在传输途中时 fdHasData 返回 0 → available 立刻返回 0 → Audio R589 循环 `while(m_client->available()>0)`（Audio.cpp:4948）见 0 即退，每条 record 要等下一轮主循环（UI 200ms 重绘）才读 → win 被钉死在 16KB×主循环频率。R613 给 bioRecv 加的 8ms 有限等待只在"已进入 tlsRead"时生效，而这里根本没调用 tlsRead，故白加。

## 改动（只 1 处代码，连接零改动）
`ats-mini/NetStream.cpp` 的 `DirectTlsClient::available()`(1987)：仿 Arduino 官方 `data_to_read()`（`mbedtls_ssl_read(NULL,0)` 驱动状态机），把 `if(!fdHasData(_sock.fd())) return 0;` 改成 mbedLeft=0 时**主动调一次 tlsRead** 驱动 mbedTLS 解密——内部 bioRecv 的 R613 有限等待此刻才真正生效，凑齐一条 record 再返回，R589 一轮可连读多条，不再看主循环脸色。无数据且等超时 → tlsRead 返回 0 → available 返回 0，语义不变。

**连接一字未动**：`DirectClient::available()`(500)、`bioRecv`(707)、`tlsRead`(718)、`openStream`/`pump`/`closeAfter` 逐字比对改前改后完全一致。不改堆/InBuff 2MB/码率/变频/UI/常量/握手。

## 状态
- 改前备份 `backup/backup_pre_r614_available_drive_20261213_1243/`；`git diff --check` 通过，唯一删代码行 = fdHasData 门控。
- **未编译**（阿龙本条未授权）：不编、不复制、不刷机，板上固件仍 b580，不含 R614。待授权编译后实测数据胶囊/坚果云吞吐是否摆脱 16KB×主循环频率、1411kbps WAV 能否稳播。
