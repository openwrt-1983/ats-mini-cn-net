# b579 — R606 无白名单国内优先 + R607 数据胶囊单连接（2026-12-13 10:52）

## 本次固件包含两条源码改动（此前均已 commit 并 push）

### R606（commit 5d5d376）无白名单 → 所有播放国内优先三段式
- 病根：`audioNetStreamOpen()` 一进函数就用 `isDomesticHost()` 判方向；无白名单表时它退化为域名关键词表，`dav.jianguoyun.com` 不在表内 → 判"国外" → 跳过国内直连探测 → 坚果云没走并发。
- 改法：无白名单表（`!IpWhiteList::available()`）时强制 `domestic=true`，把"国内→国外→再国内→报告问题"三段式放到白名单判定之前；有白名单时查表行为不变。
- 只改 `ats-mini/NetRadio.cpp`（+1 include、判定改写、+1 条 R606 日志）。连接实现、`NetStream.cpp`、传输、码率、堆、InBuff 2MB 均未动。

### R607（commit 6984387）数据胶囊不支持分片 → 恢复单连接
- 病根：R604 把"不支持分片→单连接"改成强推并发。板上 b577 实测：探测 `WHOLE(single)` 后每秒多次 `direct TLS ok`（335~1243ms 重建握手），5 路 got 1~160KB/s < 需 172KB/s，fill 贴 need=4096 下限 → 咔咔响。
- 改法：`applyProbeResult()` 里 `_rangeOk=false` 时恢复 R603 的单连接透传（握手 1 次、读整段到文件尾，实测 win=300KB+/2s 流畅）；`_rangeOk=true`（坚果云）仍走并发。
- 保留 UI 的 `2` + 红叉（含义=该源不支持分片、已自动单连接）。连接类/`openStream`/`pump` 0 改动。

## 编译信息
- 走本机 SSH：`cd <repo> && export TMPDIR=$HOME/build-tmp && mkdir -p $TMPDIR && env -u http_proxy -u https_proxy -u HTTP_PROXY -u HTTPS_PROXY -u ALL_PROXY -u all_proxy timeout -k 5 120 ./build.sh 16M`
- `REMOTE_EXIT=0`，0 error，仅既有 `gLoopBeat++` volatile warning。
- Sketch 3643559 B / 16MB，全局变量 133060 B（与 b578 一致）。
- **16M merged**：`ats-mini_16M.merged-b579.bin`，16777216 B，MD5 `65362c85e66eb788678b594f440fdc0e`，已复制到 `/mnt/sdb1/esp32/bin/`（两处 MD5 一致）。
- build-tag：编译前置 b579（避开 R605 用过的 b578），脚本自增到 b580 后已还原回 b579。
- **未刷机**：板上版本以刷机后 `/log` 的 `fw=` 为准。

## 验证标准（刷机后）
- 坚果云（无白名单）：应出现 `R606 ... no whitelist -> domestic-first` + `R596 ... domestic direct lanes ON`，UI 蓝色国内并发，支持分片正常显示并发数、无红叉。
- 数据胶囊：应出现 `R607 range NOT supported -> SINGLE stream passthrough`，TLS 握手仅 1 次，能正常出声不咔咔，UI 显示 `2` + 红叉。
