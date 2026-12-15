# R536 — 断网后网络收音机/网盘不再继续播放（所有来源统一冷却重试自愈）

## 现象
用户实测：正在播网络收音机，断网，WiFi 重连后没有继续播放（永久停播）。
根因（静态审查 + R499 台账对照）：R499 删除 `netRadioRestartLink()` 后，播放侧重试不再
主动拉 WiFi、也不等 WiFi 恢复；Network.cpp 的 WiFi 自动重连（`wifiConnected()`）连回来后
只设 DNS/NTP/状态栏，没有任何回调通知 netRadioTask 恢复播放。而 R457 的"失败不落 IDLE +
冷却轮次重试"自愈只对播客生效——电台/WebDAV/Samba/Subsonic/蜻蜓FM 在重连次数用尽后
一律 `playerState = IDLE` 停播。于是断网 → 15s 断流看护触发 → 5 次重连失败（WiFi 还没回来）
→ 落 IDLE → 之后 WiFi 恢复也没人再连，永久不播。

## 修复（只动 NetRadio.cpp）
把 R457 的冷却重试机制从"仅播客"扩展到**所有网络播放来源**。新增两个辅助函数：
- `netScheduleCooldownRetry(what)`：统一"静音 + 保持 CONNECTING（UI 显示缓冲中、非未在播放）
  + 清续播标记 + 恢复满额 + 轮次递增 + 2/4/…/20s 冷却预约"。
- `netTryReconnectCurrent()`：按当前来源分派连接——电台用 `connecttohost(stations[playerStation].url)`
  默认 UA；Samba 用 `connecttoFS`；URL 文件（WebDAV/播客/Subsonic/蜻蜓）用 `connecttohost(playUrl,…)`，
  WebDAV(owner=SHARE) 带 DAV UA。

四处"播放中失败"分支统一改调辅助函数（原仅播客保留重试、其它落 IDLE）：
1. 断流看护失败（`:2209`）——最关键，电台断网走这条；电台保留 playerStation 供重连取 URL；
2. midFail 中途读失败续播未成（`:2646`）；
3. midFail 重连次数用尽（`:2654`）；
4. noAudio 无声重连失败（`:2704`，设 noAudioRetried=true 跳过切集/失败报告）。

冷却驱动块去掉"仅播客 + curFreq==2"限制，改成所有来源 CONNECTING + 有预约即触发，用
`netTryReconnectCurrent()` 重连；成功后恢复 PLAYING / fileActive / 看护基准并清轮次。
补齐三处清理点：`netRadioToggle`/`netRadioPlay`/`netRadioPlayFs` 起播时清 `podReconNextAt/podReconRound`，
防止上一首的预约误触发。netRadioStop / netRadioPlayUrl 原有清理保留。

## 保留不改（非断网场景，避免误伤）
- 首连失败落 IDLE（用户主动点一个连不上的台，应报错而非无限重试）；
- HE-AAC 300s 无音频判失败（坏流保护，防 faad2 反复吐错触发 esp_system_abort）；
- 本地文件 20s 无音频、非渐进 M4A 超时（坏文件，ownerAutoSkips 该跳/该报）；
- 正常播完切集（trackEnded）。

## 副作用/风险
- 断网期间每轮冷却 2..20s 封顶，会周期性打日志与建连尝试（与 R457 播客同款），
  但不会每拍刷屏；WiFi 恢复后下一轮即自愈继续播放。
- 断网冷却重连从头播（无 Range 续播），与原 R457 播客一致；断流看护内的即时重连仍用
  midFailPosCache 做 Range 续播。
- 内部堆稳态碎片 20KB/最大块 6KB 未解决，与本次无关。

## 官方资料查证（2026-12-10 补做，用户追问后）
改动前未查官方文档（仅静态审查 + 复用 R457），属流程疏漏，事后补齐：
- 音频库来源：本地 `libraries/ESP32AudioI2S/library.properties` 标注 `version 4.0.1 / author schreibfaul1 / url https://github.com/schreibfaul1/ESP32-audioI2S`；已 WebFetch 官方仓库核对一致（首次误记 `schreibt-fast` 为 404，已纠正）。
- API 签名（内嵌官方库 `src/Audio.h`，即实际编译版本）与本轮调用逐条对照一致：
  - `connecttohost(const char* host, const char* user=nullptr, const char* pwd=nullptr)`；
  - `connecttoFS(fs::FS& fs, const char* path, int32_t fileStartTime=-1)`，`playFs` 定义 `static fs::FS*`（`*playFs` 传引用正确）；
  - `setHttpUserAgent(const char*)`、`isRunning() { return m_f_running; }`、`stopSong()`。以上均为项目既有用法，未引入新 API。
- 失败语义（库源码 `src/Audio.cpp:474` connecttohost）：`res` 初值 false，仅当 `m_client->connect()` 成功（`:619-627`）才置 `m_f_running=true` 并继续；连接失败返回 false、`isRunning()` 为假。本轮 `ok && audio.isRunning()` 判据成立。
- 官方 README 只给用法示例、无返回值细则，故以库源码为准；未发现与改动冲突的官方说明。

## 改前备份 / 校验
- 备份：`ats-mini/NetRadio.cpp.bak-pre-r536-20261210_1442`（改前 MD5 `8bdb6a74a775046ad837a02ec6e68924`，与源一致）。
- 改后 MD5：`f8db681a32f66e761184058dcb4cf24c`。
- `git diff --check` 通过；仅动 NetRadio.cpp 一个文件。

## 验收（待编译、待烧录实测）
断网中播放电台 → 屏幕保持"缓冲中/连接中"而非"未在播放"；WiFi 恢复后自动重连并继续出声；
WebDAV/Samba/播客/Subsonic/蜻蜓 断网后同样自愈；用户主动停播/切台后不再自动重连。
