# R606 — 无白名单时所有播放按「国内→国外→国内→报告问题」三段式，探测前置到白名单判定之前

## 背景 / 根因
- 项目已有三段式规则（`httpGet` 的 R255：直连→连接→直连→失败），播放路径 `audioNetStreamOpen()` 也已有对应三段链路。
- 但播放路径一进函数就用 `isDomesticHost()` 判方向：有白名单查表，无白名单退化为域名关键词表。坚果云 `dav.jianguoyun.com` 不在关键词表 → 判"国外" → 跳过国内直连探测、直接走连接或单连接 → 没走并发。这是坚果云没走并发的根因。

## 改了什么
- `ats-mini/NetRadio.cpp` 的 `audioNetStreamOpen()`：
  - 先判断 `IpWhiteList::available()`；**无白名单表时强制 `domestic=true`**（不信域名启发式），让所有源先探国内直连。
  - 于是所有播放统一走四段：①`probeDirect` 通 → R596 国内直连并发；②不通 → 连接（国外）；③连接不通 → `return nullptr` 回 Audio 原生直连（再国内）；④仍失败 → 既有 `reportFail` 报告问题。
  - 有白名单表时行为完全不变（仍以查表判定为准）。
  - 加 `IpWhiteList.h` include 与一条 `R606 ... no whitelist -> domestic-first` 日志便于验证。
- 连接实现、`NetStream.cpp`、传输/码率/变频、堆、InBuff 2MB 均未动；SRAM/PSRAM 均不新增。

## 固件 / 状态
- 仅源码改动，**未编译、未刷机**（本轮未授权编译）。板上固件仍为 b578，不含 R606。

## 验证标准（编译刷机后）
- 无白名单时播坚果云 1411kbps WAV：`/log` 出现 `R606 ... no whitelist -> domestic-first` + `R596 ... domestic direct lanes ON`，UI 显示蓝色国内并发。
- 国内探测不通的源：走连接；连接也不通回原生直连；都失败进播放失败报告。
- 有白名单时：判定行为与改动前一致，无回归。
