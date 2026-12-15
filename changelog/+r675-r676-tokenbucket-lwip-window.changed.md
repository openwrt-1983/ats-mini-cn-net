# R675/R676：360k/s 改严格令牌桶 + 把 64KB TCP 窗口补丁装到 arduino-cli 实际用的核心库

## 背景（纠正 23:35 的错误结论）
之前说「坚果云源站供不上」是错的：历史实测 b611 单连接峰值 596KB/s（网页显示 700K）、
本机直连坚果云 432~864KB/s（CDN 命中 11.2MB/s）、数据胶囊 20MB/s。源站供得上。

## 板端 140~150KB/s 的真因（R676，环境修复）
- 当前板端稳定 140~150KB/s ≈ lwIP 固定 `TCP_WND=5760` ÷ RTT(25~40ms)。
- Arduino core 3.3.12 预编译 `liblwip.a` 把 `TCP_WND_DEFAULT` 写死 5760，sketch 改不了。
- R631 曾重编 64KB 窗口补丁库 `fa348f55...` 并装到
  `~/.arduino15/packages/esp32/tools/esp32s3-libs/3.3.12/lib/`，但本机 arduino-cli 1.6.0
  实际链接的是内部缓存 `~/.arduino15/internal/esp32_esp32s3-libs_3.3.12_69eed4af7976e1a2/lib/liblwip.a`
  （一直是原版 `9ca446f2...`）→ 补丁从未进固件，R631「改窗口没变」是误判。
- 修复：把 `lwip_rebuild/out/liblwip.a`（TCP_WND 5760→65534、RECVMBOX 6→48）同时装到
  internal 缓存和 packages 目录；两处原库备份为 `liblwip.a.orig_r676`，可一键还原。
  内部堆(SRAM)：窗口放大走 lwIP 动态缓冲，可能增加内部堆占用（看 /log heap）；外部堆零改动。

## R675（Audio.cpp，严格 360k/s 限速）
- R674 固定 1 秒窗口在额度用尽后仍有 `cap=16384` 保底，同一秒内后续调用会继续取，
  会突破 360k 硬上限；且窗口边界前后可能 2 倍突发。
- 改为严格令牌桶：`r675Tokens` 按真实经过时间 × `360*1024=368640 B/s` 线性补充，
  桶顶=1 秒额度，取流后按实际 `r589Total` 扣减，**无保底**；首轮只给 16KB 起步。
  稳态平均严格 ≤368640 B/s；底层快时卡在 360k，底层慢时等于底层速度。
- 只改 `processWebFile()` 的 `#else` 限速结构；`#if 0` 里 R664/R669 两倍速保留；
  R642 空窗重试 / 16KB chunk / 分段提交 / 连接 / LaneStream / InBuff / 解码 / 变频 /
  WiFi / 堆 一概未动，零堆新增（2 个 static 在 .bss）。

## 验证点（刷 b668 后看 /log）
- 起播缓冲变快：InBuff 从 140KB/s 级别提升（窗口补丁生效），1411k WAV 不再抽干。
- R588 行：`rate=368640` 恒定，`cap` ≤368640，`w` 按 2s 窗口约 700~737KB（360k/s × 2s）。
- 若仍 ~140KB/s：说明窗口补丁未被链接（查 build 日志/库路径），或 RTT 问题需再调窗口。
