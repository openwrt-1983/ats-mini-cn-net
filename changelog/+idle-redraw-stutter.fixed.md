# R473 — 停播(IDLE)停在播放桌面每秒整屏重画导致卡顿

## 现象
烧录 b451 后，播完/未播停在播放桌面（`state=IDLE`）时界面持续卡顿。抓 `captures/log-lag-20261208-211416.txt`：854~897s 每秒一条 `慢 重画 290~420ms` + `R188F seg desk≈290`，一次 `dbg 循环阻塞 1234ms`，CPU 占用 66~68%，堆 `heap=11/6KB psram=674KB`（刚开机 5422KB）。

## 根因
1. 主循环播放页"动画定时器"只看 `netPlayerUiActive()`（playerUi 开着）就每 700ms 置一次 `needRedraw`，不管当前是否在播放。
2. 局刷门控 `netPlayLocalRedrawOk()` 只认 `NETRADIO_PLAYING`，IDLE 稳态被打回，这帧只能走 `drawScreen()` 整屏。
3. `desk` 段（`drawNetPlayDesktop`）实测 ≈290ms，每秒一次把主循环和堆都拖垮。
4. 3 秒整屏节流 `playUiThrottle` 只认 `owner != NONE`，IDLE 时 owner=none → 节流也不生效。

## 修复（只改 `ats-mini/ats-mini.ino`）
- 动画定时器加 `animState`（PLAYING/CONNECTING）：只有真有频谱、滚动标题、重试计数在动时才每 700ms/60ms 请求重画；IDLE 静止界面一帧都不请求。
- `animNeeded`（长标题/错误滚动）同样受 `animState` 门控，避免 IDLE 下超长"未在播放"标题触发 60ms 高频整屏。
- `playUiThrottle` 覆盖 IDLE 状态：即便时钟/状态等偶发 tick 置了 needRedraw，也节流到 3 秒一次；状态切换/按键/弹窗仍走 `playUiForceFull` / `hasInput` 独立路径即时响应。

## 不动
- 局刷函数、绘制内容、`netPlayLocalRedrawOk()` 判定本身、播客/连接/DNS 全部逻辑一律未改。

## 验证
- `git diff --check` 通过；16M 编译通过；待用户烧录实测：停播静止时不再每秒 `慢 重画`、CPU 回落、堆不再被绘制切碎，播放/切歌/按键/弹窗响应与频谱动画无回归。
