# R616 — 国内单连接换回 Arduino 官方 WiFiClientSecure（治本尝试）

- 日期：2026-12-13 13:16
- 触发：阿龙 13:13 拍板方案②「大动就大动，你还是把它改成官方 WiFiClientSecure 吧，刚刚改的（b582/R615）还是不行还是卡」。

## 背景 / 根因判断
- R589（提交 777c1af，用户实测"一点都不卡"）时代，Audio 的 `m_client` 就是 Arduino 官方 `NetworkClientSecure`（`clientsecure`，`setInsecure()`），取流循环 `while(available()>0)` 走官方**驱动式** available/read。
- R598 之后换成自写 `DirectTlsClient`，外网 1411kbps WAV 开始卡：日志铁证 `win` 恒为 98304/114688/131072B（16KB 整数倍=6/7/8 条 TLS record），每秒仅 3~4 条=主循环频率。
- R613（bioRecv 8ms 等待）没用；R614（available 改消费式）更卡（win 88→74KB/s）；R615（available 改回官方 NULL,0 驱动 + 50ms）b582 实测仍卡。三次微调都没治本。
- 结论：不再在自写客户端上打补丁，直接把国内单连接底层换回 R589 时代唯一被实测证明不卡的官方客户端。

## 改动
- 文件：`ats-mini/NetStream.cpp` 的 `directLaneConnect()`（ssl=true 分支，行 2187）。
- `new DirectTlsClient()` + `open()` → `new NetworkClientSecure()` + `setInsecure()` + `setTimeout(20000)` + `setConnectionTimeout(20000)` + `connect(host,port)==1`。
- 配置照抄 R589 时代（`setInsecure()` 兼容 WebDAV 自签/过期证书；阻塞握手只在起播同步调用、非取流热路径）。

## 连接零改动（实证）
- 连接走 `NetStream::connect()`，根本不经过 `directLaneConnect()`。
- `DirectClient` 整类 513 行改前改后逐字 diff 为空；`DirectTlsClient` 整类 diff 也为空（R613/614/615 完整保留、国内不再实例化、随时可切回）。
- git diff 只有 1 个 hunk（行 2187，directLaneConnect 内）。Audio.cpp 共用循环 / InBuff 2MB / 堆 / 码率 / 变频 / UI / 握手均未动。

## 状态
- 改前备份 `backup/backup_pre_r616_official_wifi_20261213_1316/`；`git diff --check` 通过。
- **未编译、未刷机**（阿龙本条只授权改码）：板上固件仍 b582，不含 R616。
- 待授权编译后实测：能否编过；国内单连接 win 是否摆脱 16KB×主循环频率、稳过 176KB/s、fill 不贴底；数据胶囊/坚果云 1411kbps WAV 稳播；连接不受影响。
- 若官方客户端仍卡 → 问题不在客户端实现层，需从 HTTP 请求头 / Range / audioFileRead 层面另查。
